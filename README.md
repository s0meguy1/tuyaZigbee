# tuyaZigbee
[![Build](https://github.com/doctor64/tuyaZigbee/actions/workflows/build.yml/badge.svg)](https://github.com/doctor64/tuyaZigbee/actions/workflows/build.yml)

> **MOES TS0505B: experimental custom firmware, and the conversion path works
> end to end.** A stock fixture can be converted over the air, keeps its Zigbee
> address and its Home Assistant entities, and can be converted back. What it
> adds over stock is described below. Read
> [DANGER_ZONES.md](DANGER_ZONES.md) before changing it and
> [docs/moes_ts0505b_conversion.md](docs/moes_ts0505b_conversion.md) before
> installing it.

**ATTENTION!**
Current version of firmware have a critical bug, making impossible next updates over OTA. If you don't have hardware programmer, do not install updated firmware until bug is fixed.

> The upstream warning immediately above concerns where an update is staged in
> flash. **This fork fixes that specific bug** for the MOES TS0505B target, by
> placing the staging bank where the stock Tuya bootloader actually looks (see
> "OTA that keeps working" below). It still stands for upstream builds.

## MOES TS0505B custom firmware

Replacement firmware for the Moes ZB-TDD6-RCW-4 RGB+CCT downlight
(`TS0505B` / `_TZ3210_b8jdosxo`, Tuya ZT3L module, Telink TLSR8258). It is
installed over the air, keeps the stock Tuya bootloader, and preserves the
fixture's identity so zigbee2mqtt and Home Assistant see the same device
afterwards.

**Current release: [build 52](https://github.com/s0meguy1/tuyaZigbee/releases/tag/b52)**
(2026-12-28): a fixture is [heard right after every restart](#build-52-heard-right-after-a-restart),
and since [build 50](#build-50-long-light-shows) there is room for big light shows.
Everything of [build 48](#build-48-everything-new-since-build-44) is in it: updates over
the air in a minute and a half, a brightness slider that works from 1 to 100 %, brighter colours,
white strobes, draws and a dimmer for shows, a lamp that finds its own way back to the
hub, and health numbers.

### What it looks like

Both clips are one bench fixture running the on-device light-show engine. The
effect is rendered on the chip; the network is only told *which* effect to run,
not fed a frame at a time. One group broadcast runs a whole room.

| flash | multi-scene |
| :---: | :---: |
| ![A downlight strobing red on a bench](media/light-show-flash.gif) | ![A downlight stepping through red, cyan and green](media/light-show-multi-scene.gif) |

### The hardware

The exact parts this was built for. No affiliation, no referral codes — they are
here so you can check you have the same board before flashing anything.

- **The light** — Moes ZB-TDD6-RCW-4 RGB+CCT downlight:
  <https://www.aliexpress.us/item/3256806801178235.html>
- **The bare module** — Tuya ZT3L (Telink TLSR8258), for a spare or a repair:
  <https://www.aliexpress.us/item/3256809199488861.html>

Sellers change what a listing ships without changing the listing. Confirm before
you flash: Zigbee2MQTT should report the device as `TS0505B` /
`_TZ3210_b8jdosxo`, its IEEE address should begin `0xa4c138` (a Telink chip),
and the module inside should be marked `ZT3L`.

### The on-device light-show engine

The headline feature, and the reason the rest of this exists. Fifteen effects
render **on the chip at 50 fps**, driven through the Tuya manufacturer cluster
(`0xEF00`) from a small zigbee2mqtt external converter in
[`converters/`](converters/). A whole show costs a couple of Zigbee frames
instead of a stream of them, and one group broadcast runs the whole room.

Effects: `rainbow` `pulse` `candle` `twinkle` `fire` `strobe` `wave`
`lightning` `chase` `color_step` `snow` `burst` `explode` `solid`, plus `stop`
to hand the output back to normal control.

What you can control, all of it readable back from the device:

| control | what it does |
|---|---|
| `light_show` | which effect owns the output |
| `light_show_speed` | rate, applied live without restarting the effect |
| `light_show_hue` / `_saturation` | show colour, independent of the fixture's own colour |
| `light_show_level` | show brightness, independent of the fixture's own level |
| `light_show_phase` | this fixture's offset into the effect's period |
| `light_show_index` / `_spread` | fixture position in a room, and degrees of phase per position |
| `light_show_takeover` | whether an ordinary Zigbee command stops the show |
| `light_show_duration` | run for N milliseconds, then stop |
| `light_show_density` | how much of a `burst` is sparks |
| `light_show_cue` | several of the above plus a delay, in one atomic frame |
| `light_show_cue_list` / `_cue_run` | up to 900 timed steps (64 until build 48), uploaded (7 per frame) and then played by the chip at 50 fps |
| `light_show_cue_save` / `_cue_recall` / `_cue_erase` / `_cue_slots` | shows **stored in flash on the chip**, sixteen slots (four until build 48); slot 0 comes back at power-up; recall + run is one frame (build 43) |
| `next_slot` in the last step | the show goes on with another stored list, on all fixtures at once and without a message (build 50) |
| `light_show_strobe` | a white strobe over whatever the show draws, which runs on underneath (build 45) |
| `draw` in a step, `seed` with the start | the fixtures work out among themselves who strobes: exactly as many as asked for, different every run, no messages (build 45) |
| `light_show_dimmer` | scales everything a show draws; 0 is an unseen rehearsal (build 45) |
| `light_show_color_fade` | show colours fade instead of jumping (build 45) |
| `light_show_style` | keep `chase`, `color_step`, `snow` and `wave` on the show's hue, and/or use the white LEDs for show colours too (build 45) |
| `cue_run: join` with `position` | a fixture that missed the start comes in at the right second (build 45) |
| `light_show_cue_crc` / `_slot_crcs` | checksums: is this the show it should be? (build 45) |
| `light_show_error` | why the fixture refused the last message (build 45) |

Four of those are worth calling out:

* **Shows live on the chip.** Save an uploaded cue list into one of sixteen flash
  slots and it survives power cuts; slot 0 reloads itself at power-up, and one
  group frame (`{"light_show_cue": {"cue_recall": 2, "cue_run": "run"}}`)
  recalls and starts a stored show on every fixture at once. Uploading is a
  one-time cost per show, not a pre-show ritual. (Build 43.)
* **A cue list moves choreography off the network.** Upload up to 900 timed
  steps, trigger them with one frame, and the chip plays the sequence itself, for
  seconds or for hours. A show stops being dozens of frames fighting for airtime.
* **Deferred execution makes group sync tight.** A frame carrying a delay is
  applied by every member at the same moment after receipt, rather than
  whenever each frame happens to arrive.
* **Index and spread turn a broadcast into a chase.** Give each fixture a
  position once, then a single group command runs a wave across the room in
  order.

Show state lives in the engine, not in the light's own attributes, so a colour
or brightness meant for a show never disturbs a fixture that is simply on, can
be staged while the fixture is dark, and is fully restored when the show stops.
Full reference: [docs/light_show.md](docs/light_show.md).

### Colour and output, fixed

* **Real RGB+CCT.** Both colour modes exist at once and the ZCL colour mode
  decides which drives the output. Upstream's control layer supported one or
  the other, which left the white channels unreachable on this board.
* **XY colour commands actually render.** They previously moved attributes and
  nothing else.
* **The full colour-temperature range**, with a linear map across it, so a
  converted fixture matches a stock one in the same room.
* **Stock's brightness curve, or an even one.** Out of the box a level gives the
  same light as on a stock fixture. Since build 48 a setting switches a fixture
  to an `even` scale, where the slider works over its whole length
  ([below](#everyday-light)).
* **The bottom of the dimming range works.** Levels 1 to 9 no longer all render
  identically, and the fade is smooth: level and colour ramps tick every 20 ms
  through an 8.8 fixed-point render chain (250 distinct outputs in a 5 s fade
  against 50 before), paced along a cubic in time so perceived brightness falls
  evenly.
* **A fade to off ends at black, not on a step.** Measured with calibrated
  photometry (build 43): this driver reaches full output at about a third of
  the PWM range, so the factory 1% floor is 5.7% of full light, 38% of the
  perceived range, and every fade used to sit there for a second and then cut.
  The output now ramps below the floor to black; steady levels 1-254 render
  exactly as before, so stored scenes are untouched.
* **Turning on to a dim level with a fade works** (build 44). A with-on-off
  ramp *up* from an off fixture used to trip the ZCL "reached the minimum,
  switch off" rule on its first tick and leave the light off at its target;
  the rule now applies only to ramps heading down to the minimum.
* **Scenes carry colour temperature.** They previously stored stale hue and
  saturation, so a recall came back the wrong colour.
* **`onWithTimedOff` works**, which stock ignored entirely.

### Reliability, and getting out of trouble

Every item here exists because something failed in a ceiling, where the only
way in is over the air.

* **It always comes up complete, and asks for help when it cannot stay up.**
  Starts that did not last a minute are counted; after six in a row the fixture
  asks for an update every few minutes instead of every six hours. (Until build
  17 it came up stripped down instead, which once held a healthy one hostage.)
* **It finds its own way back to the hub** when it is no longer heard (build 47),
  and tells why it restarted, was wiped or lost messages (build 45); see
  [below](#build-48-everything-new-since-build-44).
* **A boot watchdog** sized for the long unjoined boot phases, tightening to
  the stock interval only once the fixture is up and settled.
* **NV self-heal.** Inherited stock NV wedges the stack; it is classified and
  erased before the stack ever reads it, and genuine custom state is preserved
  across updates instead.
* **The reporting table is sanitized at boot**, so an update that removes an
  attribute cannot turn a restored reporting entry into a permanent boot loop.
* **A boot-reason breadcrumb** readable over the air, so a silent reset can be
  told apart from a power cut.
* **The key scanner is compiled out.** This board has no buttons, and scanning
  a floating pin factory-reset the light every few seconds.

### OTA that keeps working, and identity that survives

* **The OTA staging bank is placed where the stock bootloader looks.** Getting
  this wrong installs once and then never again, which is the upstream bug the
  warning at the top of this file describes.
* **NV is relocated** so it can never overwrite the factory blocks holding the
  board configuration and the fixture's unique address.
* **The address is read from the Tuya factory block**, so a converted fixture
  keeps its identity, its zigbee2mqtt entry, its friendly name and its Home
  Assistant history.
* **Aborted transfers resume** from their checkpoint rather than restarting.
* SDK-side fixes for the install commit path and an unbounded flash busy-wait
  travel with the tree as a verified patch set, not as hand edits.

### Installing it

#### Getting the firmware

**Prebuilt images are published as [Releases](https://github.com/s0meguy1/tuyaZigbee/releases)** —
the firmware is deliberately *not* committed to this repository, because a
rebuild of identical sources differs in its embedded date code and CRC and
would stop matching what is actually deployed.

Each release carries its images and a `SHA256SUMS`. Download and verify before
you flash anything:

```sh
gh release download b52 --repo s0meguy1/tuyaZigbee --pattern '*'
sha256sum -c SHA256SUMS
```

**Build 52 comes as an update only**, for a fixture that already runs this
firmware. No stock fixture has been converted with it, and that first step is the
one that can brick something. The last CONVERT image that stock fixtures here
really took is [build 40's](https://github.com/s0meguy1/tuyaZigbee/releases/tag/b40):
convert with that, then update to 44, to 48, to 50 and to 52.

Or without `gh`, grab the assets from the release page and check them the same
way. **Verify the sha256 at both ends** — the machine you downloaded to and the
machine Zigbee2MQTT will fetch from. An image without recorded provenance has
bricked a fixture on this project.

Prefer to build it yourself? See [Compilation](#compilation) — the full source
is here and the release is only a convenience.

#### Updating many fixtures

[`tools/fleet-ota/`](tools/fleet-ota/) holds the script that rolled builds 37 to
44 across a 49-fixture house over the air, one fixture at a time, confirming each
install by the firmware's own build stamp and gating the run on the first
fixture. Its README lists what it needs (zigbee2mqtt 2.x, an MQTT client and
the zigbee2mqtt log on the machine you run it from, an http server for the
image). Custom-to-custom only. It asks for the fast transfer described under
[Updates in a minute and a half](#updates-in-a-minute-and-a-half).

#### Newer units may not be convertible over the air

Tuya states that from TuyaOS 3.12.0 the TLSR8258 platform supports encrypted
("secure") Zigbee OTA. A stock fixture running such a build will not accept the
CONVERT image over the air, whatever its label says; it needs the SWire route.
Every fixture converted for this project so far shipped with an older build.
Check the stock firmware's date code before buying in bulk, and keep the
conversion procedure's SWire backup step regardless. (Pointed out by pvvx in
doctor64/tuyaZigbee#23.)

#### Which container

Every build emits **two** containers, and picking the wrong one wastes a transfer:

| file | mfg / image type / version | use it for |
|---|---|---|
| `light_TS0505B.zigbee` | `0x6464` / `0x0395` / build version | custom → custom updates |
| `light_TS0505B.tuya.zigbee` | `0x1141` / `0xD3A3` / `0xFFFFFFFF` | **converting a stock fixture** |

The conversion container deliberately masquerades as a stock Tuya image. That is
what makes a stock device accept it — and it is exactly why it must **never** go
in a shared OTA index, because it also matches every other stock fixture on your
mesh. Deliver it by explicit per-device URL:

```
topic:   zigbee2mqtt/bridge/request/device/ota_update/update
payload: {"id": "<ieee>", "url": "http://<host>:<port>/<file>.zigbee"}
```

For a custom-to-custom update add `"image_block_response_delay": 1`: it is the
difference between two minutes and twenty-five.

`ota_update/check` does not honour `url` and will fail against your configured
index — use `update` directly. Serve over plain HTTP from a host Zigbee2MQTT can
reach, and verify the sha256 at both ends. An image without recorded provenance
has bricked a fixture on this project.

Zigbee2MQTT also wants a few minutes of uptime before it will honour an
explicit-url update, and **never run two transfers at once** — concurrent OTAs
blew the coordinator's serial deadline here.

#### The one step that catches everyone

**Conversion erases NV, and your Zigbee network credentials live in that NV.**
The fixture must therefore **rejoin**, and you have to open permit-join *after
the install finishes*.

Until you do, a perfectly healthy fixture is indistinguishable from a dead one:
interview incomplete, every ZCL read timing out, nothing useful in the log.

Zigbee2MQTT **caps permit-join at 254 seconds** and rejects any longer request
outright, while a conversion takes roughly 35–85 minutes. So a window opened
when you start the transfer is always long gone by the time the device needs it.

```
topic:   zigbee2mqtt/bridge/request/permit_join
payload: {"time": 254}
```

Read `zigbee2mqtt/bridge/response/permit_join` and confirm it reports
`"status":"ok"`. A window you believe is open but is not will send you hunting
imaginary firmware bugs. This one step cost more time on this project than any
actual firmware bug.

A `device_leave` immediately after the install is **expected**, not a fault.

**Custom-to-custom updates need none of this.** NV is preserved, the fixture
keeps its address, interview and Home Assistant history, and permit-join stays
closed throughout.

Full procedure — including the SWire backup that is the only thing making this
reversible — is in
[docs/moes_ts0505b_conversion.md](docs/moes_ts0505b_conversion.md).

### Build 52: heard right after a restart

A small repair, and nothing else: shows, settings, messages and the converter are those
of build 50. Coming from there, just update.

After about one restart in fifty a fixture did what it was told, but its answers and
reports were lost for up to two minutes (see the
[known issue](#known-issue-sometimes-not-heard-right-after-a-restart) of build 50). The
vendor's library stores the number on its messages only if it looks at exactly the right
moment. This build stores it by distance, and the first start after an update goes well
ahead.

Measured on the bench, with the same forced jump before the restart: build 50 left 41 of
144 questions unanswered, build 52 none of 48. In the house, each of the 49 fixtures was
heard within ten seconds of the last block of its update. What to look out for in the
code: [DANGER_ZONES.md](DANGER_ZONES.md) #10.

### Build 50: long light shows

The area an update is received into is almost twice as big as an update. Its end, 136
of the chip's 1024 KB, did nothing. Now it holds light shows.

* **900 steps in a list** instead of 64, and **sixteen stored shows** instead of four:
  14,400 steps in every fixture.
* **No end at 65.5 seconds.** A step's time may be anything up to a day.
* **Shows go on by themselves.** The last step of a list can name the slot the show
  continues with. All fixtures of a room change over in the same fiftieth of a second,
  without a message. An intro can lead into a loop, or a chain of lists run all evening.
* **A slot can be emptied** (`light_show_cue_erase`).
* **Safe to store at any time:** the new show is written and read back before the old
  one goes, so a power cut leaves one of the two, complete. The slots take turns with
  the places in the flash, so none wears out first.
* **Nothing to do when updating.** Shows, settings and groups of build 48 move over by
  themselves, and everything written for build 48 plays as before. An older build still
  goes on over the air, but it finds the slots empty.
* Should a stored show ever crash a fixture, it starts without loading any after the
  fifth crash in a row, and can be reached and updated.
* The converter has to be the new one before the first fixture is updated. It speaks to
  older builds as before.

How to write such shows: [docs/light_show.md](docs/light_show.md#new-in-build-50-long-shows).
What to look out for in the code: [DANGER_ZONES.md](DANGER_ZONES.md) #9.

### Known issue: sometimes not heard right after a restart

**Fixed in [build 52](#build-52-heard-right-after-a-restart). Build 50 has it, and so has every build before it.**

* **What you see:** now and then a fixture that has just restarted, after an update or
  a power cut, does not answer. A `/get` times out, zigbee2mqtt reports a command as
  failed, an update tool may take the fixture for lost. It happened after 2 of the 98
  updates to builds 48 and 50 here, so about once in fifty restarts.
* **It is less bad than it looks.** The fixture works and does what it is told. Only its
  answers and reports get lost, on the bench for just under two minutes. Then it notices
  that the hub does not hear it and finds another way by itself. (Builds before 47 can
  not do that yet.)
* **What to do:** wait two minutes and ask again. There is no need to cut its power or to
  pair it again.
* **Why:** every Zigbee message carries a number that may only go up, and a receiver
  ignores a message with a lower one. The fixture keeps its number in flash, to go on
  above it after a restart. The vendor's library stores it only when it looks at exactly
  the right moment. When it misses that, the next start begins a little too low, and the
  other devices ignore the fixture for a while.

### Build 48: everything new since build 44

Builds 45 to 47 were steps on the bench; build 48 is what went onto the whole
house, and it is meant to stay there for a long time. Hardware, bootloader and
settings are the same as before: an update keeps network, groups, scenes and
stored shows, and nothing has to be paired or uploaded again.

#### Updates in a minute and a half

| running on the fixture | pause between blocks (zigbee2mqtt) | time for one update |
|---|---|---|
| stock, during a conversion | 250 ms, the default | 35 to 85 min ([one of them analysed](OTA_SPEED_ANALYSIS.md): 54 min, 62 bytes/s) |
| up to build 44 | 250 ms, the default | about 25 min (30 fixtures, 21 to 61) |
| up to build 44 | 1 ms | 174 to 341 s, median 213 s, about 1,070 bytes/s (48 fixtures) |
| **build 45 and later** | **1 ms** | **97 s, about 2,350 bytes/s** (228 KB) |

Two things did it, and it takes both:

* **On the hub:** `"image_block_response_delay": 1` in the update request.
  zigbee2mqtt's documentation gives 50 ms as the minimum; 2.14 takes 1. A `0` does
  *not* work, it counts as "not set" and gives the default of 250 ms.
* **In the fixture (build 45):** it asks for a whole page of 32 blocks at once (ZCL
  Image Page Request) instead of one block at a time, which cost a round trip of
  45 to 60 ms for every 48 bytes. Blocks may come in any order; a missing one is
  asked for by itself, so a lost block costs one round trip where it used to cost
  five seconds. With a hub that does not know pages it goes back to single blocks.

```
topic:   zigbee2mqtt/bridge/request/device/ota_update/update
payload: {"id": "<ieee>", "url": "http://<host>:<port>/<file>.zigbee", "image_block_response_delay": 1}
```

Still one fixture at a time. Three faults that could block every further update
until the next power cut are gone as well: a late answer that stopped the
installation, finding the network again in the middle of a download, and a bad
image that the fixture took for a finished one. An update no longer switches on a
fixture that was off.

#### Everyday light

* **A brightness slider that works over its whole length.** The LEDs give nearly
  all their light at a third of their power, so on the stock scale a quarter of
  the slider is already 71 % of the light and the lowest level 8 %. The new
  setting `brightness_curve: even` makes equal steps look equal, from 0.9 % of the
  light at level 1 to all of it at 254. Measured on a white of 245 mireds:

  | slider | 1 % | 5 % | 10 % | 25 % | 50 % | 75 % | 100 % |
  |---|---|---|---|---|---|---|---|
  | `stock` (the default) | 8 % | 19 % | 31 % | 71 % | 91 % | 95 % | 100 % |
  | `even` | 1 % | 2 % | 3 % | 9 % | 27 % | 54 % | 100 % |

  It is kept over power cuts and updates. Give it to a whole room at once, and
  convert your automations' levels with it: 51 on `stock` looks like 200 on `even`,
  127 like 242. Light shows look the same on both.
* **Turning on starts from dark**, whatever brightness is stored; no flash of the
  old level before the fade.
* **A plain On returns to the last brightness**, also after a fade to off. That
  used to leave the fixture "on" at nothing, so a wall switch bound straight to it
  could not work without a hub. A brightness or colour sent to a fixture that is
  off is remembered for its next On.
* **A fixture that says ON is lit.** The blink after joining and the identify blink
  could leave a lit one dark while it went on reporting ON.
* **Soft wall switches:** with `OnOffTransitionTime` a plain On, Off or Toggle
  fades. Off by default, kept over power cuts.
* **Fades** run evenly and end on their target on time. Colours fade too: hue,
  saturation, colour temperature, x/y, and between a colour and a white. Scenes
  fade at the speed they were stored with (it was ten times too fast), and
  Off With Effect fades.
* **Brighter colours.** Pale colours are mixed from all five LEDs: pastels give two
  to three times the light, cream and white from the colour wheel more than four
  times. Pure red and blue have no stray green in them any more (blue measures a
  fifth darker for it), and a colour keeps its tint when it is dimmed. So does a
  white on the `even` scale.
* **Colour loop** (`colorLoopSet`) works.
* **After a power cut** a coloured fixture comes back in its colour, one at the
  dimmest level at that level, and the start-up settings (on/off, level, colour
  temperature) are saved the moment they are set.
* The countdown of `onWithTimedOff` goes on under a light show.

#### Light shows

Full reference: [docs/light_show.md](docs/light_show.md).

* **64 steps** in a list (32 before), and a step may also set phase, spread,
  duration, takeover, density, colour fade, style and a strobe.
* **White strobes over a running show**, which goes on underneath and is in time
  when they end; every fixture picks its own rate if none is given.
* **Draws:** "one or two of fixtures 6 to 18 strobe now". Every fixture works out
  the same answer from one random number sent with the start. Different every run,
  never the same fixture again before all had their turn, and not one message
  during the show.
* **One dimmer for a whole show** that no step can overwrite. At 0 the show runs
  unseen: a rehearsal in the dark.
* **Colours that fade**, `chase`, `color_step`, `snow` and `wave` in the show's own
  colour if you like (a red chase), and show colours that use the white LEDs too, up
  to four times brighter.
* **Coming in late:** a fixture that missed the start joins at the right second.
* **Proof:** a checksum of the loaded list and of each stored show, and a plain
  reason when a message was refused.
* A brighter `explode`, a smoother `pulse`, and a room that somebody switches off
  stays off during a show. A setting sent to a group no longer cancels a start that
  is waiting for its moment.

#### Finding its own way back

* **Self-repair (build 47).** Every 20 to 28 minutes a fixture tells the hub whether
  it is on and wants that acknowledged. If nothing comes back it asks again, tries up
  to three other neighbours, then forgets its routes and message counters and looks
  for a new way: about two minutes in all. After that it goes on every 5 to 10
  minutes, and only as a last resort, and only while it is dark, does it restart.
  Until build 44 such a fixture stayed deaf until somebody cut its power.
* So the hub's idea of on and off is never wrong for much longer than that, and a
  fixture announces itself after every start.
* A fixture that was wiped keeps its message counter. Paired again from zero it
  could look deaf to its neighbours for days.
* After a command to a group the fixtures answer spread out instead of all at once.

#### Power cuts and the pairing gesture

* **Pairing takes five quick power cycles**, each on for half a second to two
  seconds. It was three, and the shortest flicker counted: most likely how a
  flapping mains supply wiped fixtures here three times. Starts after a crash do not
  count any more either.
* A power cut in the middle of tidying up the settings no longer wipes the fixture.
* **Touchlink is closed** on a fixture that has a network: a remote held next to it
  cannot carry it off.

#### Seeing what is going on

* **Health numbers**, read with `zigbee2mqtt/<device>/get {"health": ""}`: why it last
  restarted, uptime, restarts, faults, why it was last wiped, messages lost, channel
  busy, free timers, searches for a new route, the way its messages take to the hub,
  how often the hub was gone and how it came back.
* **It checks its own program at every start.** A damaged one says so and takes the
  same build again, instead of claiming to be up to date.
* It reports whether the radio crystal's stored calibration looks odd. It is used all
  the same: leaving it out would move the radio of a fixture that works.

#### For whoever changes this code

* **`tools/lamp_hosttest/`**: the firmware's own C code, with the vendor's ZCL,
  settings, timer and update code, runs on a PC as a pretend lamp with a pretend hub,
  radio, flash chip and five LEDs. Try every change there first.
* `tools/converter_hosttest/` does the same for the zigbee2mqtt converter.

#### Coming from an older build

* **Install the converter of this tag first**
  ([`converters/moes_ts0505b_light_show.js`](converters/moes_ts0505b_light_show.js)).
  It goes on working with older builds, shows each fixture only the controls its build
  has, and refuses the new settings for a group with an older fixture in it, because
  that one would drop the whole message.
* Nothing changes its brightness by itself: every fixture stays on `stock` until you
  choose `even`.
* A wiped fixture is back on `stock`, without groups, shows and index.

### Build 44, one day after build 43

Build 43 shipped on the evening of 2026-09-16 and build 44 on the morning of
the 17th. Here is why, so nobody has to guess.

Build 43 fixed the fade to black and added stored shows, and the household's
zigbee2mqtt converter had for ten days carried a brightness floor of 13 and a
one-second cap on fade-ups from an off fixture. Those caps had been added as a
guard against "the light issues" at the bottom of the range. With the bottom now
measured steady and the fade fixed, the owner asked for the caps to go, and they
went.

Within minutes a porch fixture showed what the caps had been hiding: a turn-on
to a dim level *with a fade* blinked once and stayed dark, while the controller
believed it was on. The cause was in the level code since build 40. The ZCL rule
"if a fade reaches the minimum level, switch off" was being checked on every
step of every with-on-off ramp, including a ramp going *up* from an off fixture,
whose first steps read level 1. The light switched on, climbed one step, read
"minimum", switched off, and finished its climb in the dark. Targets below about
25 per second of fade, from a fixture resting at level 0 or 1, all did this.
Anything brighter or faster skipped past level 1 in one stride and never showed
it, which is why two rollouts and a bench full of instruments missed it.

Build 44 changes one thing: the switch-off applies only to a ramp that is
heading *down* to the minimum. Each command records its direction when it
starts. Four new host tests drive the real level code through a climb from
level 1, a climb from level 0, a step up from the minimum and a step down onto
it; the first fails on build 43 and passes on build 44. Nothing else moved:
steady levels, the fade to black, stored shows and the light-show engine are
byte-for-byte build 43.

### Status, honestly

**Build 52 is the current release** (`v1.52s3.3`, file version `0x11343003`,
[release b52](https://github.com/s0meguy1/tuyaZigbee/releases/tag/b52)).
Build 37 introduced the light-show engine in its working form, builds 38-40
made `transition:` fades smooth, build 43 took the fade to black and put
stored shows on the chip, build 44 fixed a dim turn-on with a fade switching
itself off, build 48 is everything in its section above, build 50 made room for long
shows, and build 52 is heard right after a restart.

* **It runs on all 49 fixtures of one house** since 2026-12-28: updated over the air
  from build 50 one after the other, first one fixture, then the rest. After each update
  the tool compared build, settings, groups, show number and stored shows with before,
  and let the fixture check its own program. None was lost, and none needed a second try.
* **On the bench** the same image went onto a fixture by wire and over the air, from 50,
  back to 50, and to 52 again. The shows are build 50's, unchanged. With that one the
  processor was stopped twelve times while it was storing a show, sixteen full slots were
  kept over an update, and a show of 75 seconds over two lists was measured at the LED
  outputs.
* **On a PC** the firmware's own code runs as a pretend lamp
  (`tools/lamp_hosttest/`): power cuts at every single flash write, lost and late
  update blocks, a hub that is gone for a minute or for three days, and a house of
  49 of them.
* The fade work in builds 38-43 was measured, not eyeballed: a calibrated
  photometer (BH1750 + TSL2591) under a bench fixture, raw counts logged at
  85 samples a second. The measurements, the raw data and the tooling are in the
  companion repository under `bench_photometry/`.

Not proven:

* No long soak yet. Builds 37 to 44 ran for weeks to months in the same house,
  build 48 for a day, build 50 for a night, build 52 since the morning of its release.
* The self-repair has been provoked on the bench and in the simulation. In the
  house one fixture has used its first steps so far; the restart in the dark has
  not been needed.
* The white part of a mixed colour is worked out from the data sheets of such
  LEDs, not measured.
* Nobody else has reproduced any of this independently.

What does **not** count as evidence here, because it misled this project
repeatedly: a successful Zigbee command or attribute readback does not prove
LED output, and it does not prove the device is healthy. A fixture in a reset
loop reports normally. Confirm on hardware you can see, or with direct PWM
evidence.

Do not deploy any of this without a hardware programmer you can reach the
device with, and a tested backup and restore procedure.

`bughunt/VERIFICATION_STATUS.md` carries the evidence matrix. The copy
published here is a historical snapshot and lags the branch; treat this section
as the current statement of what is and is not proven.

(Historical notes in `bughunt/` and the `*_FINDINGS.md` files refer to a
`moes-ts0505b` branch. That was this work's branch name before it moved to
`main`; those documents are dated records and were left as written.)

This project intended to replace firmwares in TuYa devices based on Telink TLSR82XX chips
## Supported devices
Currently, implemented main code for following classes of devices:
* Lights amd LED controllers
* Switches and buttons (not include relays and switches with relays)
* Intruder Alarm Systems (IAS) sensors
* More to come!

After main code implemented, implementing new devices of same class usually much easier - only implementation specific hardware detail need to be added.  
List of currently implemented devices [Supported](docs/devices.md)  
List of work in progress devices [WIP](docs/devices-wip.md)

## Is my device supported?
Theoretically speaking, any device based on Telink zigbee chips can be supported. Practically, I worked only on TLSR8258 based devices.
You can check your device by opening it and look on board. If you see chip named TLSR8258 or tuya modules named ZT3L, ZTLC5, ZTU-IPEX, ZTU, ZT5, ZT2S, ZTC - this device theoretically can be supported.
Or look at device in zigbee2mqtt interface. If device IEEE (MAC) address begins with 0xa4c138 - this is Telink based device.

Unfortunately, for some devices replacement firmware can't be implemented. Mostly because some complex devices like thermostats, roller shaders openers, etc have two MCU. Telink chip used only for zigbee network operations, and some other MCU do real operations with hardware. This architecture used by many Tuya devices and allows manufacturer to put any Zigbee module or even WiFi/Bluetooth without changing hardware-related code.

List of unsupported devices [Unsupported](docs/devices-not-supported.md)

## Why?
Because TuYa firmware sucks, that's why :)  
But, seriously, not counting common drawbacks of TuYa devices firmware like manufacturer dependent messages and overall strange approach to zigbee standart, TS050X devices have very annoying bug: sometimes, then device receive On command, it turn on light for few seconds and turned off. I was unable to find exact condition to trigger this bug, but it happens from time to time. TS0041 does not support binding, etc.  
So, this project was born.  
This project partially based on samples from TeLink zigbee SDK.
This is continuation of earlier project [TuyaLight](https://github.com/doctor64/tuyaLight)

# Compilation
+ For Windows see: [docs/windows_build.md](docs/windows_build.md)
+ For Linux see: [docs/linux_build.md](docs/linux_build.md)

# Flashing
See [docs/flash.md](docs/flash.md)

# OTA update of Tuya firmware
See [docs/ota_tuya.md](docs/ota_tuya.md)

# OTA
See [docs/ota.md](docs/ota.md)

# Support & help
If you need assistance you can check [opened issues](https://github.com/doctor64/tuyaZigbee/issues). Feel free to help with Pull Requests when you were able to fix things or add new devices or just share the love on social media.

Check Diskord channels 
+ [#general](https://discord.gg/xSRjUS7Vpy)
+ [#development](https://discord.gg/GThy6Ednx7)
