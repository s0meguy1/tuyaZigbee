"""Drive the pretend lamp (sim.c) from Python.

    lamp = Lamp()          # a lamp fresh from the factory, with blank settings
    lamp.power_on()
    lamp.on(); lamp.run(1000)
    print(lamp.leds)       # share of full power per LED: R G B CW WW

Each Lamp is a copy of the library of its own, so a house full of them can run
side by side. A power cut throws the copy away and keeps the flash.
"""
import _ctypes
import ctypes
import os
import shutil
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
LIB = os.environ.get("LAMP_SO", os.path.join(HERE, "build", "lamp.so"))
FULL = 12000.0

ONOFF, LEVEL, COLOUR, SCENES, GROUPS, IDENTIFY, BASIC, OTA, TUYA = (
    0x0006, 0x0008, 0x0300, 0x0005, 0x0004, 0x0003, 0x0000, 0x0019, 0xEF00)


class Frame(ctypes.Structure):
    _pack_ = 1
    _fields_ = [("ms", ctypes.c_uint32), ("led", ctypes.c_uint16 * 5)]


class Sent(ctypes.Structure):
    _pack_ = 1
    _fields_ = [("ms", ctypes.c_uint32), ("cluster", ctypes.c_uint16), ("addr", ctypes.c_uint16),
                ("addrMode", ctypes.c_uint8), ("ep", ctypes.c_uint8), ("len", ctypes.c_uint16),
                ("data", ctypes.c_uint8 * 160), ("way", ctypes.c_uint16), ("tries", ctypes.c_uint8)]


class State(ctypes.Structure):
    _pack_ = 1
    _fields_ = [(n, ctypes.c_uint8) for n in
                ("onOff", "level", "colorMode", "hue", "sat", "effect", "cueRun", "cueCount")] + \
               [(n, ctypes.c_uint16) for n in ("mireds", "x", "y", "enhancedHue", "remainLevel", "onTime")] + \
               [(n, ctypes.c_uint8) for n in ("timers", "blinking", "holds", "spare")]

    def __repr__(self):
        return " ".join("%s=%d" % (n, getattr(self, n)) for n, _ in self._fields_ if n != "spare")


def u16(v):
    return bytes([v & 0xFF, (v >> 8) & 0xFF])


PROGRAM = 0x8000        # where the running program lies in the flash


def program(size=3000, fill=0xC3):
    """Something the lamp accepts as its own program: flag, length and checksum."""
    data = bytearray([fill]) * size
    data[8] = 0x4B
    data[0x18:0x1C] = size.to_bytes(4, "little")
    data[-4:] = (zlib.crc32(data[:-4]) ^ 0xFFFFFFFF).to_bytes(4, "little")
    return bytes(data)


def factory():
    """The flash of a lamp fresh from the programmer: our program and blank settings."""
    p = program()
    return b"\xff" * PROGRAM + p + b"\xff" * (0x100000 - PROGRAM - len(p))


_dir = tempfile.TemporaryDirectory(prefix="lamp-")
_count = 0


class Lamp:
    def __init__(self, flash=None, seed=1, joined=True, bound=False):
        self.flash = bytes(flash) if flash is not None else factory()
        self.analog = bytes(256)
        self.seed = seed
        self.joined = joined
        self.bound = bound
        self.lib = None
        self.seq = 0
        self.expect_faults = False

    # -- power ---------------------------------------------------------------
    def _load(self):
        global _count
        _count += 1
        self.path = os.path.join(_dir.name, "lamp%d.so" % _count)
        shutil.copy(LIB, self.path)
        self.lib = ctypes.CDLL(self.path)
        os.unlink(self.path)                # it stays loaded, and nothing is left behind if this process is killed
        for f in ("sim_boot", "sim_run", "sim_skim", "sim_stall", "sim_receive", "sim_bdbInit", "sim_bdbCommission",
                  "sim_leave", "sim_fault"):
            getattr(self.lib, f).restype = ctypes.c_int
        self.lib.sim_run.argtypes = self.lib.sim_skim.argtypes = self.lib.sim_stall.argtypes = [ctypes.c_uint32]
        self.lib.sim_receive.argtypes = [ctypes.c_uint16, ctypes.c_int, ctypes.c_uint16, ctypes.c_uint8,
                                         ctypes.c_char_p, ctypes.c_uint16]
        self.lib.sim_now.restype = ctypes.c_uint32

    def _int(self, name, value=None, kind=ctypes.c_int):
        v = kind.in_dll(self.lib, name)
        if value is not None:
            v.value = value
        return v.value

    def power_on(self, network=True, budget=-1, analog=None):
        """Start the lamp on the flash it has. `network`: tell it it is back on its network."""
        assert self.lib is None, "already on"
        self._load()
        ctypes.memmove(ctypes.addressof(ctypes.c_uint8.in_dll(self.lib, "sim_flash")), self.flash, len(self.flash))
        if analog:
            ctypes.memmove(ctypes.addressof(ctypes.c_uint8.in_dll(self.lib, "sim_analog")), analog, 256)
        self._int("sim_seed", self.seed, ctypes.c_uint32)
        self.seed = (self.seed * 48271 + 11) & 0x7FFFFFFF
        self._int("sim_joined", int(self.joined))
        self._int("sim_bound", int(self.bound))
        self._int("sim_flashBudget", budget, ctypes.c_long)
        dead = self.lib.sim_boot()
        if not dead and network:
            dead = self.lib.sim_bdbInit(int(self.joined))
        return dead

    def commissioned(self, status=0):
        """The network layer reports success: this is what starts the join blink."""
        return self.lib.sim_bdbCommission(status)

    def flash_now(self):
        return ctypes.string_at(ctypes.addressof(ctypes.c_uint8.in_dll(self.lib, "sim_flash")), 0x100000)

    def power_off(self):
        """Pull the plug: only the flash is left."""
        self.flash = self.flash_now()
        self.analog_now = ctypes.string_at(ctypes.addressof(ctypes.c_uint8.in_dll(self.lib, "sim_analog")), 256)
        faults = (self._int("sim_flashFaults"), self._int("sim_flashForbidden"), self._int("sim_bufFaults"))
        self.check()
        handle = self.lib._handle
        self.lib = None
        _ctypes.dlclose(handle)
        return faults

    def cycle(self, ms=0, **kw):
        """Power cut, power back, run for ms."""
        self.power_off()
        self.power_on(**kw)
        if ms:
            self.run(ms)

    def reboot(self, ms=0, **kw):
        """What a soft reset does: the analog registers survive as well."""
        self.power_off()
        self.power_on(analog=self.analog_now, **kw)
        if ms:
            self.run(ms)

    def check(self):
        if self.expect_faults:
            return
        for name in ("sim_flashFaults", "sim_flashForbidden", "sim_bufFaults", "sim_exceptions", "sim_tasksLost"):
            assert self._int(name) == 0, "%s = %d (last exception 0x%x)" % (
                name, self._int(name), self._int("sim_lastException"))

    # -- time ----------------------------------------------------------------
    def run(self, ms):
        dead = self.lib.sim_run(int(ms))
        if not dead and not self.expect_faults:
            self.check()
        return dead

    def skim(self, ms):
        """Like run(), a hundred times faster and coarser: for hours in which no light changes."""
        dead = self.lib.sim_skim(int(ms))
        if not dead and not self.expect_faults:
            self.check()
        return dead

    def stall(self, ms):
        return self.lib.sim_stall(int(ms))

    @property
    def now(self):
        return self.lib.sim_now()

    @property
    def dead(self):
        return self._int("sim_dead")

    # -- what it shows ---------------------------------------------------------
    @property
    def frames(self):
        """Every change of the LEDs: (ms, (R, G, B, CW, WW)), 1.0 = full power."""
        n = self._int("sim_traceLen")
        p = ctypes.POINTER(Frame).in_dll(self.lib, "sim_trace")
        return [(p[i].ms, tuple(v / FULL for v in p[i].led)) for i in range(n)]

    @property
    def ticks(self):
        n = self._int("sim_traceLen")
        return tuple(ctypes.POINTER(Frame).in_dll(self.lib, "sim_trace")[n - 1].led)

    @property
    def leds(self):
        return tuple(v / FULL for v in self.ticks)

    @property
    def light(self):
        return sum(self.leds)

    def at(self, ms):
        """What the LEDs showed at time ms."""
        last = None
        for t, v in self.frames:
            if t > ms:
                break
            last = v
        return last

    def forget(self):
        self.lib.sim_forget()

    @property
    def state(self):
        s = State()
        self.lib.sim_state(ctypes.byref(s))
        return s

    @property
    def sent(self):
        return self.sent_from(0)

    def sent_from(self, first):
        """What the lamp sent, from message number `first` on: (ms, cluster, bytes)."""
        n = self._int("sim_sentLen")
        p = ctypes.POINTER(Sent).in_dll(self.lib, "sim_sent") if n else None
        return [(p[i].ms, p[i].cluster, bytes(p[i].data[:p[i].len])) for i in range(first, n)]

    # -- frames from the network -------------------------------------------------
    def receive(self, cluster, data, group=0, src=0, ep=1):
        return self.lib.sim_receive(cluster, group, src, ep, bytes(data), len(data))

    def command(self, cluster, cmd, payload=b"", group=0, want_response=False):
        """A cluster command. Returns what the lamp answered: a list of (cluster, bytes)."""
        self.seq = (self.seq + 1) & 0xFF
        before = self._int("sim_sentLen")
        self.receive(cluster, bytes([0x01 if want_response else 0x11, self.seq, cmd]) + bytes(payload), group)
        return [(c, d) for _, c, d in self.sent_from(before)]

    def read(self, cluster, attr):
        """Read one attribute; returns its raw value bytes, or None."""
        self.seq = (self.seq + 1) & 0xFF
        before = self._int("sim_sentLen")
        self.receive(cluster, bytes([0x10, self.seq, 0x00]) + u16(attr))
        for _, c, d in self.sent_from(before):
            if c == cluster and d[2] == 0x01 and d[3:5] == u16(attr):
                return d[7:] if d[5] == 0 else None
        return None

    def write(self, cluster, attr, kind, value):
        """Write one attribute; returns the status byte."""
        self.seq = (self.seq + 1) & 0xFF
        before = self._int("sim_sentLen")
        self.receive(cluster, bytes([0x10, self.seq, 0x02]) + u16(attr) + bytes([kind]) + bytes(value))
        for _, c, d in self.sent_from(before):
            if c == cluster and d[2] == 0x04:
                return d[3]
        return None

    # -- the commands zigbee2mqtt sends --------------------------------------------
    def on(self, **kw):
        return self.command(ONOFF, 1, **kw)

    def off(self, **kw):
        return self.command(ONOFF, 0, **kw)

    def toggle(self, **kw):
        return self.command(ONOFF, 2, **kw)

    def level(self, level, ds=0, onoff=True, **kw):
        """moveToLevel(WithOnOff), what zigbee2mqtt uses for state and brightness."""
        return self.command(LEVEL, 4 if onoff else 0, bytes([level]) + u16(ds), **kw)

    def move(self, rate, up=True, onoff=False, **kw):
        return self.command(LEVEL, 5 if onoff else 1, bytes([0 if up else 1, rate]), **kw)

    def step(self, size, ds=0, up=True, onoff=False, **kw):
        return self.command(LEVEL, 6 if onoff else 2, bytes([0 if up else 1, size]) + u16(ds), **kw)

    def stop(self, onoff=False, **kw):
        return self.command(LEVEL, 7 if onoff else 3, **kw)

    def ct(self, mireds, ds=0, **kw):
        return self.command(COLOUR, 0x0A, u16(mireds) + u16(ds), **kw)

    def hs(self, hue, sat, ds=0, **kw):
        return self.command(COLOUR, 0x06, bytes([hue, sat]) + u16(ds), **kw)

    def ehs(self, hue16, sat, ds=0, **kw):
        return self.command(COLOUR, 0x43, u16(hue16) + bytes([sat]) + u16(ds), **kw)

    def xy(self, x, y, ds=0, **kw):
        return self.command(COLOUR, 0x07, u16(int(x * 65535)) + u16(int(y * 65535)) + u16(ds), **kw)

    def tuya(self, *points, group=0):
        """Datapoints (id, type, value bytes) in one frame. Returns the status of the default response."""
        data = u16(self.seq)[::-1]
        for dp, kind, value in points:
            data += bytes([dp, kind, len(value) >> 8, len(value) & 0xFF]) + bytes(value)
        for c, d in self.command(TUYA, 0, data, group=group, want_response=True):
            if c == TUYA and len(d) == 5 and d[2] == 0x0B:
                return d[4]
        return None


def val(dp, v, n=4):
    return (dp, 2, v.to_bytes(n, "big"))


def enum(dp, v):
    return (dp, 4, bytes([v]))


# The same tests also run on a lamp set to the even brightness scale (make even). Where one names an amount of light of
# the stock curve it is left out there.
EVEN = os.environ.get("LAMP_CURVE") == "even"


def close(a, b, tol=0.005):
    return all(abs(x - y) <= tol for x, y in zip(a, b))


def show(frames, every=1):
    for t, v in frames[::every]:
        print("%7d  " % t + "  ".join("%6.2f" % (100 * x) for x in v))
