#!/usr/bin/env python3
"""The zigbee2mqtt converter against the real firmware: every message it makes goes
into the pretend lamp (../lamp_hosttest), every report of the lamp comes back
through the converter.

Z2M_NODE is the command that runs node with zigbee2mqtt's libraries in reach, for
instance one that starts a container of the image that is in use."""
import json
import os
import random
import shlex
import subprocess
import sys
import unittest
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "lamp_hosttest"))
from lamp import TUYA, Lamp  # noqa: E402

CONVERTER = os.environ.get("CONVERTER", "converters/moes_ts0505b_light_show.js")
OK, MALFORMED, FAILURE = 0, 0x80, 0x01
RED, GREEN, BLUE = 0, 1, 2
DAY = 24 * 3600 * 1000


def entries(frames):
    """The list in these messages: the 9 bytes of every entry, in order."""
    out = []
    for f in frames:
        data = bytes.fromhex(f)[3 + 2:]                     # behind the ZCL header and Tuya's own number
        head = {0x7B: 1, 0x8A: 2}[data[0]]                  # where the part starts: one byte, or two
        assert data[1] == 0 and len(data) == 4 + int.from_bytes(data[2:4], "big")
        assert int.from_bytes(data[4:4 + head], "big") == len(out)
        body = data[4 + head:]
        assert len(body) % 9 == 0
        out += [body[i:i + 9] for i in range(0, len(body), 9)]
    return out


def crc(frames):
    return "%08x" % zlib.crc32(b"".join(entries(frames)))


def hue(t, h):
    return t.to_bytes(2, "big") + b"\xff\0" + h.to_bytes(2, "big") + b"\xff\xff\0"


def clock(t):
    """The lamp's clock starts again."""
    return t.to_bytes(2, "big") + b"\xfc\0" + bytes(5)


def go_on(t, slot):
    """The show goes on with the list in this slot."""
    return t.to_bytes(2, "big") + b"\xfc\1" + bytes([0, 0, 0, slot, 0])


class Node:
    """harness.js, one question at a time."""

    def __init__(self, converter=CONVERTER):
        command = shlex.split(os.environ["Z2M_NODE"]) + ["tools/converter_hosttest/harness.js", converter]
        self.p = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def ask(self, **q):
        self.p.stdin.write(json.dumps(q) + "\n")
        self.p.stdin.flush()
        return json.loads(self.p.stdout.readline())

    def close(self):
        self.p.stdin.close()
        self.p.wait(10)
        self.p.stdout.close()


class House:
    """One lamp and the hub's half of the conversation."""

    count = 0

    def __init__(self, node, build=50):
        House.count += 1
        self.node, self.build, self.number = node, build, House.count
        self.lamp = Lamp()
        self.lamp.power_on()
        self.lamp.run(2500)
        self.lamp.command(0x0004, 0, b"\x09\x00\x00")       # member of group 9
        self.state, self.seen = {}, self.lamp._int("sim_sentLen")

    def listen(self):
        new = self.lamp.sent_from(self.seen)
        self.seen += len(new)
        status = None
        for _, cluster, data in new:
            if cluster != TUYA:
                continue
            if not data[0] & 3 and data[2] == 0x0B:         # default response
                status = data[4]
                continue
            got = self.node.ask(op="heard", lamp=self.number, frame=data.hex(), cluster=cluster)
            assert "error" not in got, got
            self.state.update(got["state"])
        return status

    def play(self, frames, group):
        status = None
        for f in frames:
            data = bytearray.fromhex(f)
            assert len(data) <= 79, "%d bytes do not fit one message" % len(data)
            data[0] &= ~0x10                                # we want the default response
            self.lamp.receive(TUYA, data, 9 if group else 0)
            status = self.listen() or status
        return status

    def set(self, key, value, group=False, builds=None):
        """Returns the error text of the converter, or None; self.status is the lamp's answer."""
        got = self.node.ask(op="set", key=key, value=value, builds=builds or [self.build], group=group)
        if "error" in got:
            assert not got["frames"], "refused after %d messages were sent" % len(got["frames"])
            return got["error"]
        self.state.update(got["state"])
        self.status = self.play(got["frames"], group)
        self.frames = got["frames"]
        return None

    def get(self, key="light_show"):
        self.play(self.node.ask(op="get", key=key, builds=[self.build])["frames"], False)
        self.lamp.run(2100)
        self.listen()
        return self.state

    def power_cut(self):
        self.lamp.cycle(2500)
        House.count += 1                                    # its messages count from 0 again: the hub would take them for old ones
        self.number, self.seen = House.count, self.lamp._int("sim_sentLen")
        self.state.clear()

    def shows(self, colour):
        """Is this the colour it shows, and no other?"""
        return [v > 0.9 for v in self.lamp.leds[:3]] == [c == colour for c in (RED, GREEN, BLUE)]


@unittest.skipUnless(os.environ.get("Z2M_NODE"), "set Z2M_NODE to run it")
class Converter(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.node = Node()

    @classmethod
    def tearDownClass(cls):
        cls.node.close()

    def house(self, **kw):
        return House(self.node, **kw)

    def good(self, h, key, value, **kw):
        self.assertIsNone(h.set(key, value, **kw), (key, value))
        self.assertIn(h.status, (None, OK), (key, value))

    def test_every_setting_there_and_back(self):
        h = self.house()
        for key, value in (("light_show_speed", 37), ("light_show_phase", 200), ("light_show_hue", 123), ("light_show_hue", 360),
                           ("light_show_saturation", 44), ("light_show_index", 9), ("light_show_spread", 359), ("light_show_level", 254),
                           ("light_show_level", 255), ("light_show_takeover", "hold"), ("light_show_density", 12),
                           ("light_show_duration", 60000), ("light_show_dimmer", 40), ("light_show_color_fade", 2500),
                           ("light_show_style", "bright"), ("light_show_style", "keep_color_bright"), ("light_show_style", "keep_color"),
                           ("light_show", "pulse"), ("light_show", "stop")):
            self.good(h, key, value)
            h.state.clear()
            self.assertEqual(h.get()[key], value, key)

    def test_a_group_is_told_and_does_not_answer(self):
        h = self.house()
        n = h.seen
        self.good(h, "light_show_dimmer", 30, group=True)
        self.assertEqual(h.state["light_show_dimmer"], 30)
        self.assertEqual(h.seen, n)
        h.state.clear()
        self.assertEqual(h.get()["light_show_dimmer"], 30)

    def test_strobe(self):
        h = self.house()
        self.good(h, "light_show_cue", {"effect": "solid", "hue": 0, "saturation": 100, "level": 254})
        h.lamp.run(100)
        self.assertGreater(h.lamp.leds[0], 0.9)
        h.lamp.forget()
        h.seen = 0
        self.good(h, "light_show_strobe", {"ms": 800, "speed": 90, "level": 200}, group=True)
        h.lamp.run(700)
        white = [max(v[3:]) for _, v in h.lamp.frames]
        self.assertGreater(max(white), 0.1)
        h.lamp.run(300)
        self.assertGreater(h.lamp.leds[0], 0.9)
        self.assertEqual(max(h.lamp.leds[3:]), 0)
        self.good(h, "light_show_strobe", 5000)
        self.good(h, "light_show_strobe", {"ms": 0})
        h.lamp.run(50)
        self.assertEqual(max(h.lamp.leds[3:]), 0)

    def test_a_list_and_its_checksum(self):
        h = self.house()
        cues = [{"t": 1000 * i, "effect": "solid", "hue": 5 * i, "saturation": 100, "level": 200} for i in range(64)]
        self.good(h, "light_show_cue_list", cues)
        self.assertEqual(len(h.frames), 10)
        self.assertEqual(h.get()["light_show_cue_count"], 64)
        lamp = h.state["light_show_cue_crc"]
        h.state.clear()
        self.good(h, "light_show_cue_list", cues, group=True)
        self.assertEqual(h.state["light_show_cue_crc"], lamp)          # what the hub worked out itself
        self.assertEqual(h.state["light_show_cue_count"], 64)
        self.assertRegex(lamp, "^[0-9a-f]{8}$")
        self.good(h, "light_show_cue_save", 2)
        self.assertEqual(h.get()["light_show_slot_crcs"].split(","), ["none", "none", lamp] + 13 * ["none"])
        self.assertEqual(h.state["light_show_cue_slots"], "2")

    def test_900_entries_there_and_back(self):
        h = self.house()
        cues = [{"t": 70 * i, "hue": i % 360} for i in range(900)]
        self.good(h, "light_show_cue_list", cues)
        self.assertEqual(entries(h.frames), [hue(70 * i, i % 360) for i in range(900)])
        self.assertEqual(len(h.frames), 129)
        self.assertEqual({bytes.fromhex(f)[5] for f in h.frames}, {0x8A})
        want = {"light_show_cue_count": 900, "light_show_cue_crc": crc(h.frames), "light_show_cue_run": "stop"}
        self.assertEqual({k: h.get()[k] for k in want}, want)
        h.state.clear()
        self.good(h, "light_show_cue_list", cues, group=True)
        self.assertEqual(h.state, want)                                 # what the hub worked out itself
        self.good(h, "light_show_cue_save", 15)
        h.power_cut()
        self.assertEqual(h.get()["light_show_cue_count"], 0)            # slot 0 comes back by itself, and that is empty
        self.good(h, "light_show_cue_recall", 15)
        self.assertEqual({k: h.get()[k] for k in want}, want)
        self.assertRegex(h.set("light_show_cue_list", cues + [{"t": 63000}]), "array of 1-900")
        self.assertRegex(h.set("light_show_cue_list", cues[1:] + [{"t": 63000, "hue": 1, "phase": 1}]), "makes 901 entries on the chip; it holds 900")

    def test_a_list_changes_its_message_when_one_byte_no_longer_counts_it(self):
        h = self.house()
        for n, dp in ((255, 0x7B), (256, 0x8A)):
            self.good(h, "light_show_cue_list", [{"t": i, "hue": 1} for i in range(n)])
            self.assertEqual(entries(h.frames), [hue(i, 1) for i in range(n)])
            self.assertEqual({bytes.fromhex(f)[5] for f in h.frames}, {dp})
            self.assertEqual([h.get()[k] for k in ("light_show_cue_count", "light_show_cue_crc")], [n, crc(h.frames)])

    def test_entry_numbers_above_255(self):
        h = self.house()
        frames = self.node.ask(op="set", key="light_show_cue_list", value=[{"t": i} for i in range(400)], builds=[50])["frames"]
        h.play(frames[:43] + frames[44:], False)                        # the one with entries 301 to 307 gets lost
        self.assertIsNone(h.set("light_show_cue_run", "run"))
        self.assertNotIn(h.status, (None, OK))
        self.assertEqual(h.get()["light_show_error"], "cue list incomplete from entry 301")
        bad = bytearray.fromhex(frames[43])
        bad[3 + 2 + 4 + 2 + 2 * 9 + 3] = 101                            # the speed of the third entry in it
        self.assertNotIn(h.play([bad.hex()], False), (None, OK))
        self.assertEqual(h.get()["light_show_error"], "bad cue entry 303")

    def test_the_clock_starts_again_only_where_it_must(self):
        h = self.house()
        for times, want in (
                # as far as two bytes go: nothing of build 50 in it
                ([0, 65535], [hue(0, 0), hue(65535, 1)]),
                ([0, 40000, 65535], [hue(0, 0), hue(40000, 1), hue(65535, 2)]),
                # one ms more, and it starts again with the entry before
                ([0, 40000, 65536], [hue(0, 0), hue(40000, 1), clock(40000), hue(25536, 2)]),
                ([0, 40000, 65535, 65536], [hue(0, 0), hue(40000, 1), hue(65535, 2), clock(65535), hue(1, 3)]),
                # behind everything that happens at that moment, and that far it reaches again
                ([0, 40000, 40000, 40000, 105535], [hue(0, 0), hue(40000, 1), hue(40000, 2), hue(40000, 3), clock(40000), hue(65535, 4)]),
                ([0, 60000, 120000, 120000, 180000],
                 [hue(0, 0), hue(60000, 1), clock(60000), hue(60000, 2), hue(60000, 3), clock(60000), hue(60000, 4)]),
                # the entry before is too far away itself: full steps
                ([0, 65536], [hue(0, 0), clock(65535), hue(1, 1)]),
                ([0, 40000, 105536], [hue(0, 0), hue(40000, 1), clock(65535), hue(40001, 2)]),
                ([200000, 200000], 3 * [clock(65535)] + [hue(3395, 0), hue(3395, 1)]),
                ([0, 131070], [hue(0, 0), clock(65535), hue(65535, 1)])):
            self.good(h, "light_show_cue_list", [{"t": t, "hue": i} for i, t in enumerate(times)])
            self.assertEqual(entries(h.frames), want, times)
            self.assertEqual([h.get()[k] for k in ("light_show_cue_count", "light_show_cue_crc")], [len(want), crc(h.frames)])
        # an entry that is several on the lamp: before all of them
        self.good(h, "light_show_cue_list", [{"t": 100, "hue": 0}, {"t": 65635, "hue": 1, "phase": 90, "draw": {"first": 1, "last": 2, "count": 1, "ms": 500}}])
        self.assertEqual(entries(h.frames), [hue(100, 0), clock(100), b"\xff\xff\xfe\x70\0\0\0\x5a\0", b"\xff\xff\xfd\1\2\x11\0\5\0", hue(65535, 1)])

    def test_every_entry_keeps_its_time(self):
        h, rnd = self.house(), random.Random(50)
        for _ in range(100):
            t, cues = 0, []
            for i in range(rnd.randint(1, 40)):
                t += rnd.choice((0, 1, rnd.randint(2, 5000), rnd.randint(5000, 65535), 65535, 65536, rnd.randint(65536, 400000)))
                cues.append({"t": t, "hue": i})
            self.good(h, "light_show_cue_list", cues)
            # read as the lamp reads it
            before, zero, earlier, got = 0, 0, None, []
            for e in entries(h.frames):
                t = zero + int.from_bytes(e[:2], "big")
                self.assertGreaterEqual(t, before)
                before = t
                if e[2] == 0xFC:
                    earlier, zero = zero, t
                    continue
                got.append({"t": t, "hue": int.from_bytes(e[4:6], "big")})
                if earlier is not None:                                 # without the last start of the clock it was out of reach
                    self.assertGreater(t - earlier, 65535)
                earlier = None
            self.assertEqual(got, cues)

    def test_a_group_is_taken_to_hold_what_the_lamp_counts(self):
        h = self.house()
        cues = [{"t": 0, "hue": 5, "phase": 9}, {"t": 70000, "draw": {"first": 5, "last": 6, "count": 1, "ms": 500}}, {"t": 150000, "hue": 7, "next_slot": 3}]
        self.good(h, "light_show_cue_list", cues, group=True)
        told = dict(h.state)
        # two entries; a start of the clock and the draw; another start, the hue, and on to the next list
        self.assertEqual(told, {"light_show_cue_count": 2 + 2 + 3, "light_show_cue_crc": crc(h.frames), "light_show_cue_run": "stop"})
        h.state.clear()
        self.assertEqual({k: h.get()[k] for k in told}, told)

    def test_a_loop_of_100_seconds(self):
        h = self.house()
        self.good(h, "light_show_cue_list", [{"t": 0, "effect": "solid", "hue": 0, "saturation": 100, "level": 254}, {"t": 70000, "hue": 120},
                                             {"t": 90000, "hue": 240}, {"t": 100000}])
        # the last entry says nothing but how long the loop is
        self.assertEqual(entries(h.frames)[1:], [clock(65535), hue(4465, 120), hue(24465, 240), (34465).to_bytes(2, "big") + b"\xff\0\xff\xff\xff\xff\0"])
        self.good(h, "light_show_cue_run", "loop", group=True)
        start = h.lamp.now
        for turn in range(3):
            for t, colour in ((60, RED), (69940, RED), (70060, GREEN), (89940, GREEN), (90060, BLUE), (99940, BLUE)):
                h.lamp.run(start + 100000 * turn + t - h.lamp.now)
                self.assertTrue(h.shows(colour), (turn, t, h.lamp.leds))

    def test_a_show_goes_on_in_another_slot(self):
        h = self.house()
        self.good(h, "light_show_cue_list", [{"t": 0, "hue": 240}, {"t": 80000, "hue": 120}, {"t": 90000, "effect": "stop"}])
        self.good(h, "light_show_cue_save", 9)
        self.good(h, "light_show_cue_list", [{"t": 0, "effect": "solid", "hue": 0, "saturation": 100, "level": 254}, {"t": 3000, "hue": 0, "phase": 7, "next_slot": 9}])
        # what else is in that entry comes first
        self.assertEqual(entries(h.frames)[1:], [b"\x0b\xb8\xfe\x70\0\0\0\7\0", hue(3000, 0), go_on(3000, 9)])
        self.assertEqual([h.get()[k] for k in ("light_show_cue_count", "light_show_cue_crc")], [4, crc(h.frames)])
        self.good(h, "light_show_cue_save", 4)
        self.good(h, "light_show_cue", {"cue_recall": 4, "cue_run": "run"}, group=True)
        start = h.lamp.now
        for t, colour in ((60, RED), (2940, RED), (3060, BLUE), (82940, BLUE), (83060, GREEN), (92940, GREEN)):
            h.lamp.run(start + t - h.lamp.now)
            self.assertTrue(h.shows(colour), (t, h.lamp.leds))
        self.assertEqual(h.get()["light_show_cue_run"], "run")
        self.assertEqual([h.get()[k] for k in ("light_show_cue_run", "light_show_error")], ["stop", "none"])        # 2 s later
        # a lamp that missed the start finds its way into the second list
        self.good(h, "light_show_cue", {"cue_recall": 4, "cue_run": "join", "position": 84000}, group=True)
        h.lamp.run(200)
        self.assertTrue(h.shows(GREEN), h.lamp.leds)
        # an entry with nothing else is one entry
        self.good(h, "light_show_cue_list", [{"t": 5000, "next_slot": 0}])
        self.assertEqual(entries(h.frames), [go_on(5000, 0)])
        self.good(h, "light_show_cue_list", [{"t": 0}, {"t": 70000, "next_slot": "15"}])
        self.assertEqual(entries(h.frames)[1:], [clock(65535), go_on(4465, 15)])
        for cues in ([{"t": 0, "next_slot": 5}, {"t": 0}], [{"t": 0, "next_slot": 5}, {"t": 9, "next_slot": 6}]):
            self.assertRegex(h.set("light_show_cue_list", cues) or "sent", "cue 0 next_slot: only the last entry")

    def test_a_loop_over_two_lists(self):
        h = self.house()
        first = [{"t": 0, "effect": "solid", "hue": 0, "saturation": 100, "level": 254}, {"t": 3000, "next_slot": 9}]
        for last, colours in (({"t": 2000}, 3 * [BLUE, GREEN]),                             # the second goes on nowhere: it repeats
                              ({"t": 2000, "next_slot": 4}, [BLUE, GREEN, RED, RED, RED, BLUE])):       # back to the first: round both
            for slot, cues in ((9, [{"t": 0, "hue": 240}, {"t": 1000, "hue": 120}, last]), (4, first)):
                self.good(h, "light_show_cue_list", cues)
                self.good(h, "light_show_cue_save", slot)
            self.good(h, "light_show_cue", {"cue_recall": 4, "cue_run": "loop"}, group=True)
            start = h.lamp.now
            for second, colour in enumerate(3 * [RED] + colours):
                for t in (1000 * second + 60, 1000 * second + 940):
                    h.lamp.run(start + t - h.lamp.now)
                    self.assertTrue(h.shows(colour), (last, t, h.lamp.leds))
            self.good(h, "light_show_cue", {"cue_run": "stop"}, group=True)

    def test_sixteen_slots(self):
        h, want = self.house(), []
        for n in range(16):
            self.good(h, "light_show_cue_list", [{"t": 0, "hue": n}])
            want.append(crc(h.frames))
            self.good(h, *(("light_show_cue_save", n) if n % 2 else ("light_show_cue", {"cue_save": n})))
        self.assertEqual(h.get()["light_show_cue_slots"], "0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15")
        self.assertEqual(h.state["light_show_slot_crcs"].split(","), want)
        for n in range(16):
            self.good(h, *(("light_show_cue_recall", n) if n % 2 else ("light_show_cue", {"cue_recall": n})))
            self.assertEqual(h.get()["light_show_cue_crc"], want[n], n)
        for n in (0, 7, 15) + tuple(set(range(16)) - {0, 7, 15}):
            self.good(h, *(("light_show_cue_erase", n) if n % 2 else ("light_show_cue", {"cue_erase": n})), group=n == 7)
            want[n] = "none"
            self.assertEqual(h.get()["light_show_slot_crcs"].split(","), want, n)
            self.assertEqual(h.state["light_show_cue_slots"], ",".join(str(i) for i in range(16) if want[i] != "none") or "none")
        self.assertIsNone(h.set("light_show_cue_recall", 12))
        self.assertNotIn(h.status, (None, OK))
        self.assertEqual(h.get()["light_show_error"], "slot 12 is empty")

    def test_only_one_thing_with_a_slot_in_a_message(self):
        h = self.house()
        for cue in ({"cue_save": 1, "cue_recall": 1}, {"cue_save": 1, "cue_erase": 2}, {"cue_erase": 5, "speed": 9, "cue_recall": 1},
                    {"cue_save": 1, "cue_recall": 2, "cue_erase": 3}):
            self.assertRegex(h.set("light_show_cue", cue) or "sent", "only one of them in a message, got cue_", cue)

    def test_the_new_kinds_of_entry(self):
        h = self.house()
        self.good(h, "light_show_index", 12)
        cues = [{"t": 0, "effect": "solid", "hue": 0, "saturation": 100, "level": 254, "color_fade": 0, "takeover": "hold"},
                {"t": 1000, "draw": {"first": 12, "last": 12, "count": 1, "ms": 500, "speed": 80}},
                {"t": 3000, "strobe": {"ms": 400}},
                {"t": 4000, "hue": 240},
                {"t": 5000, "effect": "chase", "spread": 40, "density": 10, "phase": 90, "style": "keep_color"},
                {"t": 6000, "level": 20},
                {"t": 7000, "effect": "stop"}]
        self.good(h, "light_show_cue_list", cues)
        # two settings and an effect, a draw, a strobe, a hue, four settings and an effect, a level, the end
        self.assertEqual(h.get()["light_show_cue_count"], 3 + 1 + 1 + 1 + 5 + 1 + 1)
        h.lamp.forget()
        h.seen = 0
        start = h.lamp.now
        self.good(h, "light_show_cue", {"cue_run": "run", "seed": "random"}, group=True)
        h.lamp.run(8000)
        white = [t - start for t, v in h.lamp.frames if max(v[3:]) > 0.05 and 0 < t - start < 5000]
        self.assertTrue(any(1000 <= t < 1500 for t in white))
        self.assertTrue(any(3000 <= t < 3400 for t in white))
        self.assertFalse([t for t in white if not (1000 <= t < 1520 or 3000 <= t < 3420)])
        self.assertGreater(h.lamp.at(start + 4500)[2], 0.9)

    def test_draws_of_a_range_count_up(self):
        h = self.house()
        draw = {"first": 6, "last": 18, "min": 1, "max": 2, "ms": 900}
        porch = {"first": 0, "last": 5, "count": 1, "ms": 900}
        self.good(h, "light_show_cue_list", [{"t": 0, "draw": draw}, {"t": 0, "draw": porch}, {"t": 1000, "draw": draw}, {"t": 1000, "draw": porch}])
        self.assertEqual([e[6] for e in entries(h.frames)], [0, 0, 1, 1])
        self.assertEqual([e[5] for e in entries(h.frames)], [0x12, 0x11, 0x12, 0x11])
        self.assertEqual(h.get()["light_show_cue_crc"], crc(h.frames))

    def test_the_number_of_a_draw_has_one_byte(self):
        h = self.house()
        draw = {"first": 6, "last": 18, "count": 1, "ms": 900}
        self.good(h, "light_show_cue_list", [{"t": 100 * i, "draw": draw} for i in range(300)])
        self.assertEqual([e[6] for e in entries(h.frames)], [i % 256 for i in range(300)])
        self.assertEqual(h.get()["light_show_cue_crc"], crc(h.frames))
        # one that is given counts on from there, round the end as well
        self.good(h, "light_show_cue_list", [{"t": 0, "draw": dict(draw, number=254)}] + [{"t": i, "draw": draw} for i in range(1, 4)])
        self.assertEqual([e[6] for e in entries(h.frames)], [254, 255, 0, 1])
        self.assertIsNotNone(h.set("light_show_cue_list", [{"t": 0, "draw": dict(draw, number=256)}]))

    def test_join_late(self):
        h = self.house()
        cues = [{"t": 0, "effect": "solid", "hue": 0, "saturation": 100, "level": 254}, {"t": 5000, "hue": 240}, {"t": 9000, "effect": "stop"}]
        self.good(h, "light_show_cue_list", cues)
        self.good(h, "light_show_cue", {"cue_run": "join", "position": 6000}, group=True)
        h.lamp.run(100)
        self.assertGreater(h.lamp.leds[2], 0.9)
        self.good(h, "light_show_cue", {"cue_run": "join", "position": 0}, group=True)      # it is running: nothing happens
        h.lamp.run(100)
        self.assertGreater(h.lamp.leds[2], 0.9)
        h.lamp.run(3000)
        self.assertEqual(h.get()["light_show_cue_run"], "stop")

    def test_join_beyond_65_seconds(self):
        h = self.house()
        self.good(h, "light_show_cue_list", [{"t": 0, "effect": "solid", "hue": 0, "saturation": 100, "level": 254}, {"t": 70000, "hue": 120},
                                             {"t": 200000, "hue": 240}, {"t": 300000, "effect": "stop"}])
        for position, colour, value in ((65535, RED, "02ffff"), (65536, RED, "0400010000"), (69000, RED, "0400010d88"),
                                        (70000, GREEN, "0400011170"), (199000, GREEN, "0400030958"), (299000, BLUE, "0400048ff8")):
            self.good(h, "light_show_cue", {"cue_run": "join", "position": position}, group=True)
            self.assertTrue(h.frames[0].endswith("860200" + value), h.frames)
            h.lamp.run(100)
            self.assertTrue(h.shows(colour), (position, h.lamp.leds))
            self.good(h, "light_show_cue", {"cue_run": "stop"}, group=True)
        self.good(h, "light_show_cue", {"cue_run": "join", "position": DAY})
        self.assertIsNotNone(h.set("light_show_cue", {"cue_run": "join", "position": DAY + 1}))

    def test_the_lamp_says_what_was_wrong(self):
        h = self.house()
        self.assertEqual(h.get()["light_show_error"], "none")
        self.assertIsNone(h.set("light_show_cue_run", "run"))
        self.assertNotIn(h.status, (None, OK))
        self.assertRegex(h.get()["light_show_error"], "cue list incomplete")
        self.assertIsNone(h.set("light_show_cue_recall", 3))
        self.assertEqual(h.get()["light_show_error"], "slot 3 is empty")

    def test_older_lamps_are_left_alone(self):
        h = self.house()
        new = [("light_show_strobe", {"ms": 5}), ("light_show_dimmer", 5), ("light_show_color_fade", 5), ("light_show_style", "bright"),
               ("light_show_cue_run", "join"), ("light_show_cue", {"cue_run": "run", "seed": 1}), ("light_show_cue", {"cue_run": "run", "position": 1}),
               ("light_show_cue", {"dimmer": 1}), ("light_show_cue", {"cue_run": "join_loop"}),
               ("light_show_cue_list", [{"t": 0, "strobe": {"ms": 5}}]), ("light_show_cue_list", [{"t": 0, "phase": 5}]),
               ("light_show_cue_list", [{"t": i} for i in range(33)])]
        for key, value in new:
            for builds, group in (([44], False), ([45, 44], True), ([45, 45, 0], True)):
                self.assertRegex(h.set(key, value, builds=builds, group=group) or "sent", "needs firmware build 45", (key, value, builds))
            for builds, group in (([45], False), ([45, 46], True), ([45, "other"], True)):
                self.assertIsNone(h.set(key, value, builds=builds, group=group), (key, value, builds))
        old = [("light_show_cue", {"effect": "burst", "hue": 220, "level": 254, "delay": 10, "cue_run": "loop"}),
               ("light_show_cue_list", [{"t": i} for i in range(32)]), ("light_show_cue_run", "run")]
        for key, value in old:
            self.assertIsNone(h.set(key, value, builds=[45, 44], group=True))
            self.assertNotIn("light_show_cue_crc", h.node.ask(op="set", key=key, value=value, builds=[45, 44], group=True)["state"])

    def test_lamps_before_build_50_are_left_alone(self):
        h = self.house()
        new = [("light_show_cue_save", 4), ("light_show_cue_recall", 15), ("light_show_cue_erase", 0), ("light_show_cue", {"cue_save": 15}),
               ("light_show_cue", {"cue_recall": 4, "cue_run": "run"}), ("light_show_cue", {"cue_erase": 3}),
               ("light_show_cue", {"cue_run": "run", "position": 65536}), ("light_show_cue_list", [{"t": 0}, {"t": 65536}]),
               ("light_show_cue_list", [{"t": 0, "next_slot": 1}]), ("light_show_cue_list", [{"t": i} for i in range(65)]),
               ("light_show_cue_list", [{"t": i, "phase": 1, "spread": 1, "hue": 1} for i in range(22)])]         # 66 on the lamp
        for key, value in new:
            for builds, group in (([48], False), ([45], False), ([0], False), ([50, 48], True), ([44, 50, 50], True), ([50, 50, 0], True)):
                self.assertRegex(h.set(key, value, builds=builds, group=group) or "sent", "needs firmware build 50", (key, value, builds))
            for builds, group in (([50], False), ([50, 51], True), ([50, "other"], True)):
                self.assertIsNone(h.set(key, value, builds=builds, group=group), (key, value, builds))
        # what they do know still goes to them, and is the same to every build
        old = [("light_show_cue_save", 3), ("light_show_cue_recall", 0), ("light_show_cue", {"cue_recall": 3, "cue_run": "run", "seed": 5, "delay": 400}),
               ("light_show_cue", {"cue_run": "join", "position": 65535}), ("light_show_cue_list", [{"t": 1023 * i, "hue": i} for i in range(64)]),
               ("light_show_cue_list", [{"t": 0, "strobe": {"ms": 5}}, {"t": 65535, "draw": {"first": 5, "last": 6, "count": 1, "ms": 500}}])]
        for key, value in old:
            sent = []
            for builds, group in (([45], False), ([48], False), ([50], False), ([50, 48], True), ([45, 50], True)):
                self.assertIsNone(h.set(key, value, builds=builds, group=group), (key, value, builds))
                sent.append([bytes.fromhex(f)[5:] for f in h.frames])   # the datapoints, without the number of the message
            self.assertEqual(sent, 5 * [sent[0]], key)

    def report(self, *points):
        """What the hub makes of a report with these datapoints, (number, type, value) each."""
        House.count += 1
        data = b"\x19\1\2\0\1" + b"".join(bytes([dp, kind]) + len(v).to_bytes(2, "big") + v for dp, kind, v in points)
        return self.node.ask(op="heard", lamp=House.count, frame=data.hex(), cluster=TUYA)["state"]

    def test_reports_of_old_lamps_and_new_ones(self):
        crcs = [0x1234, 0, 0xFFFFFFFF, 0x89ABCDEF]
        text = ["00001234", "none", "ffffffff", "89abcdef"]
        four = b"".join(c.to_bytes(4, "big") for c in crcs)
        for points, want in (
                (((0x7D, 2, b"\x40"), (0x80, 5, b"\x0f")), {"light_show_cue_count": 64, "light_show_cue_slots": "0,1,2,3"}),
                (((0x7D, 2, b"\3\x84"), (0x80, 5, b"\x80\5")), {"light_show_cue_count": 900, "light_show_cue_slots": "0,2,15"}),
                (((0x80, 5, b"\0"),), {"light_show_cue_slots": "none"}),
                (((0x80, 5, b"\0\0"),), {"light_show_cue_slots": "none"}),
                (((0x80, 5, b"\xff\xff"),), {"light_show_cue_slots": ",".join(map(str, range(16)))}),
                (((0x85, 0, four),), {"light_show_slot_crcs": ",".join(text)}),
                (((0x85, 0, 4 * four),), {"light_show_slot_crcs": ",".join(4 * text)})):
            self.assertEqual(self.report(*points), want)
        for value, want in ((b"\0\0\0", "none"), (b"\0\0\0\0", "none"), (b"\5\0\x3f", "cue list incomplete from entry 63"),
                            (b"\5\0\x83\3", "cue list incomplete from entry 899"), (b"\4\x8a\x2c\1", "bad cue entry 300"),
                            (b"\6\0\3", "slot 3 is empty"), (b"\6\0\x0f\0", "slot 15 is empty"), (b"\7\0\x0b\0", "slot 11 could not be written or read"),
                            (b"\2\x8a\0", "unknown setting cue_load16"), (b"\3\x8b\0\0", "value out of range: cue_erase"), (b"\2\x99\0\0", "unknown setting 0x99")):
            self.assertEqual(self.report((0x89, 0, value)), {"light_show_error": want})

    def test_nonsense_is_not_sent(self):
        h = self.house()
        for key, value in (("light_show_strobe", {}), ("light_show_strobe", {"ms": -1}), ("light_show_strobe", {"ms": 5, "color": 1}),
                           ("light_show_strobe", {"ms": 5, "speed": 101}), ("light_show_dimmer", 101), ("light_show_style", "loud"),
                           ("light_show_cue", {}), ("light_show_cue", {"sparkle": 1}), ("light_show_cue", {"seed": -1}),
                           ("light_show_cue_list", []), ("light_show_cue_list", [{"t": 5}, {"t": 4}]), ("light_show_cue_list", [{"t": 0, "colour": 4}]),
                           ("light_show_cue_list", [{"t": 0, "draw": {"first": 5, "last": 4, "count": 1, "ms": 500}}]),
                           ("light_show_cue_list", [{"t": 0, "draw": {"first": 5, "last": 6, "min": 2, "max": 1, "ms": 500}}]),
                           ("light_show_cue_list", [{"t": 0, "draw": {"first": 5, "last": 6, "ms": 500}}]),
                           ("light_show_cue_list", [{"t": 0, "draw": {"first": 5, "last": 6, "count": 3, "ms": 500}}]),   # more than there are lamps
                           ("light_show_cue_list", [{"t": 0, "draw": {"first": 5, "last": 6, "count": 1}}]),
                           ("light_show_cue_list", [{"t": DAY + 1}]), ("light_show_cue_list", [{"t": DAY}]),                    # 1319 entries of clock
                           ("light_show_cue_save", 16), ("light_show_cue_recall", 16), ("light_show_cue", {"cue_erase": 16}),
                           ("light_show_cue_list", [{"t": 0, "next_slot": 16}]), ("light_show_cue_list", [{"t": 0, "next_slot": None}])):
            self.assertIsNotNone(h.set(key, value), (key, value))
        for slot in ("", " ", None, [], [3], {}, True, False, -1, 16, 1.5, "all"):       # most of them would do for 0 or 1
            self.assertRegex(h.set("light_show_cue_erase", slot) or "sent", "must be an integer 0-15", slot)
            self.assertRegex(h.set("light_show_cue", {"cue_erase": slot}) or "sent", "must be an integer 0-15", slot)

    def test_health(self):
        h = self.house(build=45)
        h.lamp.run(12000)
        got = h.get("health")["health"]
        self.assertEqual({k: got[k] for k in ("last_restart", "restarts", "faults", "last_fault", "last_wipe", "program", "crystal_trim")},
                         {"last_restart": "power", "restarts": 1, "faults": 0, "last_fault": "none", "last_wipe": "foreign settings",
                          "program": "intact", "crystal_trim": "default"})
        self.assertRegex(got["program_checksum"], "^[0-9a-f]{8}$")
        self.assertGreater(got["uptime"], 10)
        self.assertGreater(got["timers_free"], 10)
        self.assertEqual([got[k] for k in ("refused_as_old", "route_searches", "not_acknowledged", "out_of_buffers")], [0] * 4)
        self.assertEqual(len(got), 19)
        self.assertRegex(h.node.ask(op="get", key="health", builds=[44])["error"], "build 45")
        h.build = 47
        got = h.get("health")["health"]
        self.assertEqual(len(got), 27)
        self.assertEqual({k: v for k, v in got.items() if k.startswith("hub_") and k != "hub_silent"},
                         {"hub_unanswered": 0, "hub_way": "none known", "hub_back_by_itself": 0, "hub_back_another_way": 0,
                          "hub_back_after_new_start": 0, "hub_ways_left": 0, "hub_restarts": 0})
        self.assertGreater(got["hub_silent"], 10)

    def test_brightness_curve(self):
        h = self.house(build=48)
        self.assertEqual(h.get("brightness_curve")["brightness_curve"], "stock")
        for curve, number in (("even", 1), ("stock", 0)):
            for group in (False, True):
                h.lamp.write(TUYA, 0x0020, 0x20, bytes([1 - number]))
                h.state.clear()
                self.assertIsNone(h.set("brightness_curve", curve, group=group))
                self.assertEqual(h.state, {"brightness_curve": curve})
                self.assertEqual(h.lamp.read(TUYA, 0x0020), bytes([number]))
                h.state.clear()
                self.assertEqual(h.get("brightness_curve"), {"brightness_curve": curve})
        for value in ("Even", "", None, 1, True, "square"):
            self.assertRegex(h.set("brightness_curve", value) or "sent", "must be one of stock, even", value)
        for builds, group in (([47], False), ([48, 47], True), ([48, 44], True), ([48, 48, 0], True)):
            self.assertRegex(h.set("brightness_curve", "even", builds=builds, group=group) or "sent", "needs firmware build 48", builds)
        self.assertIsNone(h.set("brightness_curve", "even", builds=[48, 49, "other"], group=True))
        self.assertRegex(h.node.ask(op="get", key="brightness_curve", builds=[47])["error"], "build 48")

    def test_what_is_offered(self):
        new = {"light_show_strobe", "light_show_dimmer", "light_show_color_fade", "light_show_style", "light_show_cue_crc", "light_show_slot_crcs",
               "light_show_error"}
        b50, b48, b47, b45, b44, stock = (set(self.node.ask(op="exposes", build=b)["names"]) for b in (50, 48, 47, 45, 44, 0))
        self.assertEqual(b50, b48)                # no slider for light_show_cue_erase: one touch would empty a slot
        self.assertEqual(b48 ^ b47, {"brightness_curve"})
        self.assertEqual(b47, b45)
        self.assertEqual(b45 - b44, new)
        self.assertFalse(b44 - b45)
        self.assertEqual(stock, set())

    def test_the_limits_that_are_offered(self):
        size = {}
        for build, slot, moment, length in ((44, 3, 65535, 32), (45, 3, 65535, 64), (48, 3, 65535, 64), (50, 15, DAY, 900)):
            got = self.node.ask(op="exposes", build=build)
            size[build] = got["json"]
            e = {x["name"]: x for x in got["list"]}
            cue = {x["name"]: x for x in e["light_show_cue"]["features"]}
            entry = {x["name"]: x for x in e["light_show_cue_list"]["item_type"]["features"]}
            for x in [e["light_show_cue_save"], e["light_show_cue_recall"], cue["cue_save"], cue["cue_recall"]]:
                self.assertEqual(x["value_max"], slot, build)
                self.assertIn("flash slot 0-%d " % slot, x["description"].replace(".", " "), build)
            self.assertEqual(entry["t"]["value_max"], moment)
            self.assertIn("up to %d timed entries" % length, e["light_show_cue_list"]["description"])
            if build >= 45:
                self.assertEqual(cue["position"]["value_max"], moment)
            self.assertEqual([x.get("value_max") for x in (cue.get("cue_erase", {}), entry.get("next_slot", {}))],
                             2 * [15 if build >= 50 else None])
        self.assertLess(size[50], 1.05 * size[48])              # the hub publishes it once for every lamp of the house


if __name__ == "__main__":
    unittest.main(verbosity=1)
