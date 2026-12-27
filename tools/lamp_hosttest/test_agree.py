#!/usr/bin/env python3
"""Shows and ordinary commands, mixed at random. Whatever happened, the LEDs and
what the lamp says of itself must agree in the end:

  * under "release" any command ends the show, and the lamp shows its own light;
  * under "hold" a lamp somebody switched off is dark until somebody switches it on;
  * a stop gives the lamp back, and it lands where its commands left it;
  * and after a power cut it is what it was before.

    AGREE_RUNS=20000 AGREE_FROM=5000 python3 test_agree.py      more, and other ones
"""
import os
import random
import unittest

from lamp import COLOUR, IDENTIFY, ONOFF, TUYA, Lamp, close, enum, u16, val
from test_light import DARK, drawn
from test_show import (BURST, CUE_RUN, CUE_SAVE, CUE_RECALL, DELAY, DIMMER, DURATION, EFFECT, EXPLODE, HUE, KEEP, POSITION,
                       PULSE, SHOWLEVEL, SOLID, STEADY, STROBE, STYLE, TAKEOVER, draw, put, step, strobe, upload)

CURVE = 0x20
RUNS = int(os.environ.get("AGREE_RUNS", 1200))
FIRST = int(os.environ.get("AGREE_FROM", 0))


class Episode:
    def __init__(self, seed):
        self.rnd = random.Random(seed)
        self.log = []
        self.hold = self.rnd.random() < .5
        self.lamp = Lamp(seed=seed + 1)
        self.lamp.power_on()
        self.lamp.run(300)
        self.lamp.write(ONOFF, 0x4003, 0x30, b"\xff")
        self.lamp.tuya(val(0x73, self.rnd.randrange(4)), group=9)

    def say(self, what):
        self.log.append("%d %s" % (self.lamp.now, what))

    def ds(self):
        return self.rnd.choice((0, 0, 1, 10, 10, 25))

    def a_list(self):
        rnd, t, out, number = self.rnd, 0, [], 0
        for _ in range(rnd.randrange(1, 9)):
            t += rnd.choice((0, 40, 300, 700, 1500))
            kind = rnd.randrange(8)
            if kind < 3:
                out.append(draw(t, 0, 3, 1, 2, number, rnd.randrange(1, 12)))
                number += 1
            elif kind == 3:
                out.append(put(t, *rnd.choice(((STYLE, 2), (DURATION, 400), (0x81, 254 << 24 | 60 << 16 | 600)))))
            elif kind == 4 and self.hold:
                out.append(put(t, TAKEOVER, rnd.randrange(2)))
            elif kind == 5:
                out.append(step(t, STEADY))
            else:
                out.append(step(t, rnd.choice((KEEP, SOLID, SOLID, EXPLODE, STROBE, PULSE, BURST)), rnd.randrange(101), rnd.randrange(400),
                                100, rnd.choice((KEEP, 254, 40, 0)), rnd.choice((0, 0, 8))))
        return out

    def anything(self):
        rnd, lamp = self.rnd, self.lamp
        start = (enum(CUE_RUN, rnd.choice((1, 2, 2, 3, 4))), val(POSITION, rnd.choice((0, 0, 900, 4000))))
        name, do = rnd.choice((
            ("on", lamp.on), ("off", lamp.off), ("toggle", lamp.toggle),
            ("level", lambda: lamp.level(rnd.randint(2, 254), self.ds())), ("level 0", lambda: lamp.level(0, self.ds())),
            ("plain level", lambda: lamp.level(rnd.randint(1, 254), self.ds(), onoff=False)),
            ("move", lambda: lamp.move(rnd.choice((20, 120, 255)), rnd.random() < .5, rnd.random() < .5)),
            ("step", lambda: lamp.step(rnd.randint(1, 120), self.ds(), rnd.random() < .5, rnd.random() < .5)),
            ("stop", lamp.stop), ("ct", lambda: lamp.ct(rnd.randint(153, 500), self.ds())),
            ("hs", lambda: lamp.hs(rnd.randint(0, 253), rnd.randint(50, 254), self.ds())),
            ("loop", lambda: lamp.command(COLOUR, 0x44, bytes([0x0F, rnd.randint(0, 2), rnd.randint(0, 1)]) + u16(rnd.randint(1, 9)) + u16(0) + b"\0\0")),
            ("join blink", lamp.commissioned), ("identify", lambda: lamp.command(IDENTIFY, 0x40, bytes([rnd.choice((0, 1, 2)), 0]))),
            ("on for", lambda: lamp.command(ONOFF, 0x42, b"\0" + u16(rnd.randint(1, 30)) + u16(0))),
            ("list", lambda: (upload(lamp, self.a_list()), lamp.tuya(*start, group=9))),
            ("list", lambda: (upload(lamp, self.a_list()), lamp.tuya(*start, group=9))),
            ("list, later", lambda: (upload(lamp, self.a_list()), lamp.tuya(*start, val(DELAY, 200), group=9))),
            ("save", lambda: lamp.tuya(val(CUE_SAVE, 1))), ("recalled", lambda: lamp.tuya(val(CUE_RECALL, 1), *start)),
            ("again", lambda: lamp.tuya(*start, group=9)),
            ("effect", lambda: lamp.tuya(enum(EFFECT, rnd.randint(1, 14)), group=9)),
            ("effect for", lambda: lamp.tuya(enum(EFFECT, rnd.randint(1, 14)), val(DURATION, 600), group=9)),
            ("strobe", lambda: lamp.tuya(strobe(rnd.choice((100, 900, 2500)), 80), group=9)),
            ("show level", lambda: lamp.tuya(val(SHOWLEVEL, rnd.choice((0, 40, 254, 255))), group=9)),
            ("show colour", lambda: lamp.tuya(val(HUE, rnd.randint(0, 360)), group=9)),
            ("dimmer", lambda: lamp.tuya(val(DIMMER, rnd.choice((0, 50, 100))), group=9)),
            ("show stop", lambda: lamp.tuya(rnd.choice((enum(EFFECT, STEADY), enum(CUE_RUN, 0))), group=9)),
            ("curve", lambda: lamp.write(TUYA, CURVE, 0x20, bytes([rnd.randrange(2)]))),
        ))
        self.say(name)
        do()

    def off(self):
        rnd, lamp = self.rnd, self.lamp
        name, do = rnd.choice((("OFF", lamp.off), ("OFF by level", lambda: lamp.level(0, self.ds())), ("OFF by level 1", lambda: lamp.level(1, self.ds())),
                               ("OFF with effect", lambda: lamp.command(ONOFF, 0x40, b"\0\0"))))
        self.say(name)
        do()

    def other(self):
        rnd, lamp = self.rnd, self.lamp
        name, do = rnd.choice((("ON", lamp.on), ("LEVEL", lambda: lamp.level(rnd.randint(2, 254), self.ds())), ("CT", lambda: lamp.ct(rnd.randint(153, 500), self.ds())),
                               ("PLAIN LEVEL", lambda: lamp.level(rnd.randint(1, 254), self.ds(), onoff=False)), ("HS", lambda: lamp.hs(rnd.randint(0, 253), 254, self.ds())),
                               ("STEP", lambda: lamp.step(30, self.ds(), rnd.random() < .5))))
        self.say(name)
        do()

    def end_what_never_ends(self):
        self.lamp.command(COLOUR, 0x44, bytes([0x01, 0, 0]) + u16(0) + u16(0) + b"\0\0")
        self.lamp.command(IDENTIFY, 0x40, bytes([0xFF, 0]))
        self.lamp.stop()


def slack(state):
    """A colour is kept finer than the 8 bits of its attributes, and in pale
    orange half a step of hue moves the red LED by 3 %."""
    return 0.0015 if state.colorMode == 2 or not state.onOff else 0.04


class Agree(unittest.TestCase):
    def honest(self, e, what):
        s = e.lamp.state
        self.assertTrue(close(e.lamp.leds, drawn(s, e.lamp.read(TUYA, CURVE)), slack(s)),
                        "%s: LEDs %s, but %r\n%s" % (what, ["%.4f" % v for v in e.lamp.leds], s, "; ".join(e.log)))

    def dark(self, e, what, ms=6000):
        e.lamp.forget()
        e.lamp.run(ms)
        self.assertEqual([v for _, v in e.lamp.frames if v != DARK], [], "%s\n%s" % (what, "; ".join(e.log)))
        self.assertEqual(e.lamp.state.onOff, 0, "%s\n%s" % (what, "; ".join(e.log)))

    def episode(self, seed):
        e = Episode(seed)
        rnd, lamp = e.rnd, e.lamp
        if e.hold:
            lamp.tuya(enum(TAKEOVER, 1), group=9)
        for _ in range(rnd.randint(1, 9)):
            e.anything()
            lamp.run(rnd.choice((0, 5, 20, 90, 400, 1500)))
        lamp.run(220)                             # a start with a delay has happened by now
        lamp.run(rnd.randrange(900))
        if e.hold:
            e.off()
            lamp.run(2600)
            self.dark(e, "seed %d: switched off under hold" % seed)
            e.say("ON")
            lamp.level(150)
            lamp.run(50)
        else:
            (e.off if rnd.random() < .5 else e.other)()
            self.assertEqual((lamp.state.effect, lamp.state.cueRun), (0, 0), "seed %d\n%s" % (seed, "; ".join(e.log)))
            if e.log[-1].split()[1] == "OFF":
                lamp.run(2600)
                self.dark(e, "seed %d: switched off" % seed)
            else:
                e.end_what_never_ends()
                for _ in range(4):
                    lamp.run(3000)
                    self.honest(e, "seed %d: after a command" % seed)
            for _ in range(rnd.randint(0, 3)):
                e.anything()
                lamp.run(rnd.choice((0, 20, 400)))
            lamp.run(220)
        e.say("SHOW STOP")
        lamp.tuya(enum(EFFECT, STEADY), enum(TAKEOVER, 0), group=9)
        e.end_what_never_ends()
        lamp.run(6000)
        self.honest(e, "seed %d: after a stop" % seed)
        before = lamp.leds
        e.say("POWER CUT")
        lamp.cycle(3000)
        self.honest(e, "seed %d: after a power cut" % seed)
        self.assertTrue(close(lamp.leds, before, slack(lamp.state)), "seed %d: %s before the power cut, now %s\n%s" % (seed, before, lamp.leds, "; ".join(e.log)))
        lamp.power_off()

    def test_whatever_happens(self):
        for seed in range(FIRST, FIRST + RUNS):
            self.episode(seed)


if __name__ == "__main__":
    unittest.main()
