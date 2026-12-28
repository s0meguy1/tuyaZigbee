# The pretend lamp

The firmware's own sources (light, colour, level, on/off, scenes, shows, settings,
updates) and the vendor's ZCL, settings, timer and update code, compiled for the
PC. `sim.c` supplies the rest: a clock, a 1 MB flash chip, five PWM outputs, a
radio that writes down what is sent, and the few parts of the vendor library that
exist only as chip code. `lamp.py` drives it from Python.

```
make            # build and run every test, about 10 s with -j
make lib        # only build build/lamp.so
make SDK=/path/to/tl_zigbee_sdk
python3 test_light.py -k toggle      # one test, once built
```
The SDK has to be the patched one the firmware is built from. Without it the
tests are skipped with a message, not failed.

| file | what it tries |
|---|---|
| `test_light.py` | is the light what the lamp says it is? on, off, fades, colours, scenes, timers, blinking |
| `test_show.py` | light shows: lists, draws, strobes, joining late, stored shows |
| `test_bigshow.py` | 900 steps, sixteen slots, shows longer than a minute and over several lists; storing, moving and emptying with the power cut at every moment; updates that lie next to the shows |
| `test_agree.py` | shows and commands mixed at random: do the LEDs and the reported state agree in the end? `AGREE_RUNS=20000` for more |
| `test_power.py` | power cuts at every single flash operation, quick power cycles, the reset gesture |
| `test_ota.py` | updates against a pretend hub: lost, late, repeated and wrong blocks, power cuts, bad images |
| `test_health.py` | restart reasons, counters, damaged program, touchlink, spread-out reports |
| `test_hub.py` | the hub does not answer: other ways, forgetting, restarting in the dark, a whole evening without a hub |
| `test_hub_outage.py` | the hub is there for a moment only, sends but hears nothing, comes back later than the power: what that does to a house |
| `test_curve.py` | the brightness curve `even`: even steps, the lowest level, the same tint when dimmed, fades, shows, a power cut. `make even` runs the light and show tests with it as the default |

```python
lamp = Lamp()                 # fresh from the factory
lamp.power_on()
lamp.on(); lamp.run(1000)
print(lamp.leds)              # share of full power: R G B CW WW
lamp.cycle(500)               # power cut, back on, and 500 ms later
print(lamp.state)             # what it says about itself
```

* Time is simulated: a day takes seconds, and timers fire in 1 ms steps as on the
  chip. `lamp.frames()` returns every change of the LEDs with its time.
* `power_on(budget=n)` cuts the power at the n-th flash operation.
* `Lamp(flash=other.flash)` starts a second lamp, or another build
  (`LAMP_SO=...`), on the same settings: how the way from build 44 to 45 and back
  is tested.
* Each `Lamp` is its own copy of the library: a house full of them can run in one
  test.

What it cannot show: radio range, real interrupt timing, stack use, the bootloader
and anything inside the closed network library. That needs the bench lamp.
