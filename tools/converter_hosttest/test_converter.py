#!/usr/bin/env python3
"""The zigbee2mqtt converter against the real firmware: every message it makes goes
into the pretend lamp (../lamp_hosttest), every report of the lamp comes back
through the converter.

Z2M_NODE is the command that runs node with zigbee2mqtt's libraries in reach, for
instance one that starts a container of the image that is in use."""
import json
import os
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

    def __init__(self, node, build=45):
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
        self.assertEqual(h.get()["light_show_slot_crcs"], "none,none,%s,none" % lamp)
        self.assertEqual(h.state["light_show_cue_slots"], "2")
        self.assertRegex(h.set("light_show_cue_list", cues + [{"t": 64000}]), "makes 65 entries|array of 1-64")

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
        raw = bytes.fromhex(h.frames[0])[3 + 2 + 4 + 1:]
        entries = [raw[9 * i:9 * i + 9] for i in range(4)]
        self.assertEqual([e[6] for e in entries], [0, 0, 1, 1])
        self.assertEqual([e[5] for e in entries], [0x12, 0x11, 0x12, 0x11])
        self.assertEqual(h.get()["light_show_cue_crc"], "%08x" % zlib.crc32(b"".join(entries)))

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
                           ("light_show_cue_list", [{"t": 0, "draw": {"first": 5, "last": 6, "count": 1}}])):
            self.assertIsNotNone(h.set(key, value), (key, value))

    def test_health(self):
        h = self.house()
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
        b48, b47, b45, b44, stock = (set(self.node.ask(op="exposes", build=b)["names"]) for b in (48, 47, 45, 44, 0))
        self.assertEqual(b48 ^ b47, {"brightness_curve"})
        self.assertEqual(b47, b45)
        self.assertEqual(b45 - b44, new)
        self.assertFalse(b44 - b45)
        self.assertEqual(stock, set())


if __name__ == "__main__":
    unittest.main(verbosity=1)
