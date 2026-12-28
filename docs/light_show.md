# The light-show engine, builds 36 to 50

The on-device engine behind `light_show*` in zigbee2mqtt. This is the reference
for anyone writing a show against it; the consumer-side summary lives on the
Home Assistant host (`MOES_CUSTOM_FIRMWARE_CAPABILITIES_READ_FIRST.md`), the
wire format in `light/moes_fxwire.h`, the renderers in `light/light_effects.c`.

Build 36 introduced most of it, build 43 the shows stored in flash, build 45 the
part marked "build 45", build 50 long shows. It was written against the first real show
(`script.self_destruct_sequence` v3, 19 fixtures, 2026-09-02) and its wish
list. That show needed 36 group frames and 19 unicasts on a transport measured
at ~1.55 group frames per second, and half its design effort went into spacing
frames. The point of this build is that the same show is one upload and one
trigger.

## New in build 50: long shows

| what | up to build 48 | build 50 |
|---|---|---|
| steps in one list | 64 | **900** |
| shows stored in the lamp | 4 | **16**, each of up to 900 steps |
| how long a list can last | 65.5 s | as long as you like (every 65.5 s costs one step) |
| more than one list | the hub starts each | a list **goes on to the next by itself**: `next_slot` |
| emptying a slot | not possible | `light_show_cue_erase` |

Nothing old changes: lists, settings and messages of build 48 play the same, bit for
bit, and an update takes the four stored shows along. What is new is refused by an
older lamp, and the converter does not send it to a group that has one in it.

16 slots of 900 steps are 14,400 steps in every lamp; the busiest show written so far
takes about 320. For orientation: a list with ten changes a second is full after a
minute and a half, one with a change every two seconds after half an hour.

## New in build 45

| what | how |
|---|---|
| white strobe over whatever the show draws | `light_show_strobe`, or `strobe` in a cue |
| the lamps pick who strobes, exactly one or two of them, without a message | `draw` in a cue, `seed` with the start |
| a master fader no cue can change | `light_show_dimmer`; 0 runs the show unseen |
| 64 cues; cues that set phase, spread, duration, takeover, density, style, colour fade | `light_show_cue_list` |
| a lamp that missed the start comes in at the right second | `cue_run: join` with `position` |
| colours that fade | `light_show_color_fade` |
| chase, color_step, snow and wave in the show's colour | `light_show_style: keep_color` |
| show colours from the white LEDs too, four times the light | `light_show_style: bright` |
| did the upload arrive? is the stored show the right one? | `light_show_cue_crc`, `light_show_slot_crcs` |
| why was a message refused? | `light_show_error` |

An older build refuses a frame with any of these in it, whole. The converter
therefore refuses to send them to a group that still has an older lamp in it.

## What changed from build 35, in one table

| wish-list item | build 36-37 |
|---|---|
| 1. fixture index + effects that use it | `light_show_index` (persisted) + `light_show_spread`; phase now really offsets every periodic effect |
| 2. deferred execution | `delay` in a `light_show_cue` frame: every member applies the frame `delay` ms after receipt |
| 3. on-chip cue list | `light_show_cue_list` (32 entries) + `light_show_cue_run` |
| 4. effect brightness independent of ZCL level | `light_show_level` (255 = follow) |
| 5. effects surviving a Level command | `light_show_takeover: hold` |
| 6. run-for-N-then-stop | `light_show_duration` |
| 7. decreasing transitions | **not changed**: the level logic ramps correctly on the host in both directions (see below); needs a real PWM measurement |
| 8. the two stop paths agree | yes: show colour lives in the engine, every stop returns to the fixture's own ZCL state |
| 9. wave/chase/color_step/snow | `wave` does follow hue (its hue swings ±85°, which is why it drew more than solid); the other three own their colour and are now documented as such |
| 10. burst density vs speed | `light_show_density` (percent of slots), speed then sets the in-burst flash rate |
| 11. readable state | the chip reports every value after a unicast write and on `/get` |
| 12. stage colour while off | show hue/saturation/level can be written to a dark fixture; nothing shows until an effect runs |
| timeline drift (F14) | the timeline now runs on the system clock, not a callback count |
| "please don't regress" list | `onWithTimedOff`, per-fixture randomness, live datapoint writes, restart-on-resend, own-colour effects at full: all kept |

## Model

The engine owns a small **show state**, all of it settable over the Tuya
cluster and all of it reported back:

| key | wire | default | meaning |
|---|---|---|---|
| `light_show` | effect enum 0..14 | `stop` | which renderer owns the LEDs; `stop` releases them |
| `light_show_speed` | 1..100 | 50 | rate; applies live without restarting |
| `light_show_phase` | 0..359° | 0 | this fixture's own offset into the effect's period |
| `light_show_index` | 0..254, 255 none | none | **persisted in NV**; set once per fixture, unicast only |
| `light_show_spread` | 0..359° | 0 | extra phase per index step |
| `light_show_hue` | 0..359°, 360 follow | follow | show colour; follow = the fixture's own colour (white when it is in colour-temperature mode) |
| `light_show_saturation` | 0..100% | 100 | show saturation |
| `light_show_level` | 0..254, 255 follow | follow | show brightness; follow = the fixture's own level, 0 when it is off |
| `light_show_takeover` | release / hold | release | what a ZCL command does to a running effect |
| `light_show_duration` | ms, 0 forever | 0 | an effect stops itself after this |
| `light_show_density` | 0 auto, 1..100% | 0 | burst: share of one-second slots that spark |
| `light_show_cue_run` | stop / run / loop / join / join_loop | stop | the sequencer |
| `light_show_dimmer` | 0..100% | 100 * | scales everything the show draws, strobes too; 0 = runs unseen |
| `light_show_color_fade` | ms | 0 * | how long every change of hue or saturation takes |
| `light_show_style` | normal / keep_color / bright / keep_color_bright | normal * | see "Style" |
| strobe level | 1..254, in `light_show_strobe` | 254 * | brightness of the white strobes |

The four marked * (build 45) belong to one show: they go back to their defaults
once nothing runs any more, and with every `stop`. **Nothing else is reset by a
stop.** The rest of the state is always exactly what was last written (or what a
cue entry set). That is deliberate, and it means a show must clean up after
itself explicitly, in one frame:

```json
{"light_show_cue": {"effect":"stop", "hue":360, "saturation":100, "level":255,
                    "duration":0, "density":0, "speed":50, "phase":0,
                    "spread":0, "takeover":"release", "cue_run":"stop"}}
```

Reset **every** parameter you touched, not just the visible ones. A leftover
`duration` is the trap: it is invisible until someone starts an unrelated
effect on that fixture weeks later and it stops itself a few seconds in. A
leftover `takeover: hold` is the other one, because ordinary on/off and
brightness commands then stop rendering that fixture. `index` is the exception
worth keeping, since it describes where the fixture is and is persisted for
that reason. A loaded cue list is harmless once `cue_run` is `stop`, and is
cleared by uploading a new list or by any power cycle.

A `stop` ends what ran so far, and the rest of its frame is for what comes next
(build 45): `{"cue_run": "stop", "effect": "solid", "hue": 240}` ends the list and
shows blue. Up to build 44 the stop of a list came last and took the effect with
it.

Effective phase = `(phase + index × spread) mod 360`. With 19 fixtures indexed
0..18 in spatial order and spread 19, one group broadcast of `pulse` is a
brightness wave through the house; `chase`/`rainbow` a colour wheel across it;
`strobe` a running strobe. Phase is a head start: a lamp with a higher index is
*ahead*, so the light travels from the high numbers to the low ones. For the
other direction use `360 - spread`. The random effects (`burst`, `twinkle`,
`lightning`, `candle`, `fire`, `snow`) ignore phase: each fixture draws its own
seed per run, so a room scatters from one broadcast with nothing to set.

### Colour and level are show state, not fixture state

Builds 27-35 wrote `light_show_hue` into the ZCL colour attributes. That is
what turned an occupied kitchen blue during a pre-show, and why a `stop`
left a red fixture behind while a Level command restored white (F4/F5/F10).
Now:

* a hue/saturation/level write to an idle fixture changes nothing visible; the
  values are staged and the next effect uses them;
* a write to a running effect applies on its next frame, no restart;
* every stop (datapoint `stop`, a ZCL command under `release`, a duration
  running out, a cue entry with `effect: stop`) renders the fixture's own
  on/off, level and colour again. With a `light_show_color_fade` set, a colour
  change on a running effect fades instead of jumping (build 45).

An **explicit level** renders an effect at that brightness regardless of the
fixture's on/off state - sparks at full on a dark room, no flare first. It also
scales the own-colour effects (`fire`, `explode`, `candle`,
`snow`, `lightning`, `rainbow`, `chase`, `color_step`), which otherwise render
at full from any state, as the blasts rely on. Level 0 is a blackout the effect
survives. `fade` (in the same cue frame or cue-list entry) ramps the level
linearly.

### Takeover policy

`release` (default): any on/off, level, colour or scene command ends the show and
takes the output - the right thing when a person grabs the colour picker. Build
45: also a cue list that is between two steps and shows nothing just then; before,
its next step lit the lamp again. `hold`: the effect keeps the LEDs; level/colour
commands update the fixture's own attributes underneath it (visible immediately
wherever the show follows the fixture, and what the fixture lands on at stop); an
OFF of any kind, also one that fades, blacks the effect out and an ON brings it
back, with no re-arm; until then no cue lights it again (build 45). `hold`
persists until you change it, so end a show with `takeover: release`.

### Style (build 45)

`normal` looks as before: colours from the red, green and blue LEDs, and `chase`,
`color_step`, `snow` and `wave` in colours of their own. `keep_color` keeps those
four on the show's hue, so that a red alarm can chase without turning green.
`bright` mixes show colours from all five LEDs, white ones included: the pure
colours stay what they are, everything paler gets far brighter, and white is four
times the light red, green and blue make together.

### White strobes (build 45)

```json
{"light_show_strobe": {"ms": 800}}
{"light_show_strobe": {"ms": 800, "speed": 90, "level": 200}}
{"light_show_strobe": 0}
```
A white flicker over whatever the show draws, for that long. The effect and the
cue list run on underneath and are where they should be when it ends. Without a
`speed` every lamp picks its own (60 to 100). A strobe also works on a lamp that
runs no show, dark or lit, and gives the light back afterwards. `0` ends a
running one.

## Frames

One Tuya frame can carry several datapoints and is applied atomically:
parameters first, then the effect (a restart, even of the same effect), then
`cue_run`. Any invalid value rejects the whole frame. With `delay`, the frame
is applied `delay` ms after receipt on every member; a newer frame, delayed or
not, replaces a pending one. So:

```json
{"light_show_cue": {"effect":"burst","hue":220,"saturation":100,"level":254}}
```
lights blue sparks on a dark room in one frame (was FLARE + BLUE_MIX + BURST),
and
```json
{"light_show_cue": {"effect":"explode","speed":100,"delay":400}}
```
arms the blast 400 ms ahead so that group jitter does not smear it.

The composite carries `effect speed phase spread hue saturation level fade
delay duration takeover density cue_run cue_save cue_recall`, and from build 45
`strobe dimmer seed position color_fade style`. A complete frame is under 76
bytes, the converter refuses anything larger.

## Cue list

Up to 900 entries (64 before build 50, 32 before build 45) of `{t, effect, speed, hue, saturation,
level, fade}`; `t` in ms from the start, entries in time order, omitted fields
keep their value, `effect: stop` releases the output while the sequence
continues. Uploaded seven per frame (`light_show_cue_list`, so 32 entries is five
frames, sent before the show), started with `light_show_cue_run: run` (or `loop`,
where the last entry's `t` is the loop length and its settings apply at the
wrap). `stop` aborts the sequence and the effect; so does `light_show: stop`. A
list with a lost frame refuses to run (`light_show_error` names the first missing
entry). Once a list has been run, saved or recalled it is closed: whatever is
uploaded then belongs to a new one, also when the frame with its first entries
got lost (build 45; before, the old entries filled the hole). The uploaded list is
RAM until it is **stored** (below).

From build 45 an entry may also carry `phase`, `spread`, `duration`, `takeover`,
`density`, `color_fade`, `style` and `strobe` (`{"ms", "speed"?, "level"?}` or
just the ms). On the chip each of those is an entry of its own, placed right
before the plain one at the same `t`, so it counts towards the 900;
`light_show_cue_count` is the number of entries on the chip.

### Longer than 65 seconds (build 50)

`t` may be anything up to a day. On the wire it has two bytes, 65.5 s, so the
converter puts in an entry that starts the lamp's clock again wherever one is
needed, and counts the rest from there. You write the time from the start of the
show, always. Those entries count towards the 900 and are part of
`light_show_cue_count` and the checksum.

900 entries are 129 messages. To one lamp they take about three seconds; to a group,
with the hub's usual pace for groups, a minute and a half. Send them ahead of the
show, save them, and compare the checksum. A lamp needs about 150 ms to store 900
entries and answers nothing in that time.

### One list after the other (build 50)

```json
{"light_show_cue_list": [
  {"t": 0, "effect": "solid", "hue": 0, "saturation": 100, "level": 254},
  {"t": 90000, "next_slot": 5}
]}
```
At 90 s the lamp loads the list in slot 5 and plays it, its times counted from
there. Only the last entry can have a `next_slot`. No message is needed, so all
lamps of a room do it in the same fiftieth of a second, whatever the radio does.
Everything the show has set goes with it: dimmer, takeover, seed, colour, fades.

* **`loop`** repeats the list that ends, so an intro can go on to a loop:
  slot 0 plays once, goes on to slot 1, and slot 1 goes round and round. Lists that
  go on to each other in a circle go round all of them, with `run` as well.
* **If the slot is empty the show ends there** and the lamp goes back to its own
  light. `light_show_error` says `slot 5 is empty`.
* **`position`** may lie in a later list, up to a day in: the lamp works its way
  there through all of them before it shows anything.
* The draws of the next list count from 0 again. Give its first draw a `number`, or
  it picks the same lamps as the list before.

### Draws: the lamps pick for themselves (build 45)

```json
{"t": 12000, "draw": {"first": 6, "last": 18, "min": 1, "max": 2, "ms": 900}}
```
At 12.0 s between one and two of the lamps with index 6 to 18 strobe white for
900 ms (`count` instead of `min` and `max` for a fixed number, `speed` for a
fixed speed). Every lamp works out the whole draw for itself, from the show's
`seed` and the number of the draw, so all of them agree on who it is and nothing
goes over the air. The seed puts the lamps of the range in a random order and
every draw takes the next `max` of them, so nobody is picked again before all
the others had their turn. Give all draws of a range the same `max`, and vary
`min`: with a changing `max` the turns overlap.

Upload the list to every lamp of the range, and send one new seed with every
start, or every performance looks the same:

```json
{"light_show_cue": {"cue_recall": 0, "cue_run": "run", "seed": "random"}}
```
Draws over different ranges are independent; each range counts its own draws. A
lamp without an index never takes part.

### Joining late (build 45)

`cue_run: join` (or `join_loop`) starts the list only on lamps that are not
running it; a lamp that is does not even notice. With `position` (ms) it comes in
at that point, with every setting the earlier cues made and every fade as far as
the others' are:

```json
{"light_show_cue": {"cue_recall": 0, "cue_run": "join", "position": 4200, "seed": 81723}}
```
Sent to the group a second or so after the start, with the *same* seed as the
start, this brings in any lamp that missed the first message.

### Did it arrive? (build 45)

`light_show_cue_crc` is a checksum over the loaded list, `none` while a part of
it is missing, and `light_show_slot_crcs` the same for the stored ones
(`"b34c2990,none,none,none"`, from build 50 sixteen of them). It is a plain CRC-32 over the entries as they are
sent, so two lamps with the same show report the same value and a script can
compare one lamp with the next instead of counting entries.

## Stored shows (build 43)

The chip has sixteen flash slots for shows, 0 to 15 (four before build 50).
`light_show_cue_save: n` stores the complete uploaded list in slot `n`; it survives
power cuts, reboots and updates.
`light_show_cue_recall: n` loads slot `n` back into the cue list, replacing
whatever is there and stopping a running list. **Slot 0 is the default show:
it is reloaded into the cue list at power-up**, so after a power cut
`light_show_cue_run: run` plays it with no upload at all.

Recall and run go in one frame, and a frame goes to a group:

```
zigbee2mqtt/kitchen_ceiling/set  {"light_show_cue": {"cue_recall": 2, "cue_run": "run"}}
```

is one broadcast that recalls slot 2 on every member and starts them together.
The upload therefore happens once per show per fixture (five frames each, or
five broadcasts for a whole group - verify each member's `light_show_cue_crc`
with a `/get` afterwards), and every performance after that is one frame. `save`
and `recall` in the same frame are rejected, as is a save of an incomplete list
or a recall of an empty slot; the report carries `light_show_cue_slots` (e.g.
`"0,2"`) so a `/get` shows what each fixture holds. `light_show_cue_erase: n`
(build 50) empties a slot; it can not go into one message with a save or a recall.

A show is written once when it is saved, never per run. The new one is complete and
read back before the old one goes, so a power cut at any moment leaves the old show
or the new one. The slots take turns with seventeen places in the flash, so saving
over and over wears all of them out evenly: together they are good for well over a
million saves. Up to build 48 the shows were kept among the lamp's settings; build 50
moves them to their new place the first time it starts. **Going back to an older
build empties the slots** (DANGER_ZONES.md #9).

The ceiling half of the self-destruct show, as a cue list (P1 = 23.19 s,
det_lead folded into the trigger's `delay`):

```json
{"light_show_cue_list": [
  {"t": 0,     "effect": "burst",   "hue": 220, "saturation": 100, "level": 254},
  {"t": 1450,  "effect": "twinkle"},
  {"t": 12500, "hue": 0},
  {"t": 13250, "speed": 1, "effect": "strobe"},
  {"t": 15700, "speed": 3},  {"t": 17300, "speed": 6},  {"t": 18900, "speed": 12},
  {"t": 20000, "speed": 20}, {"t": 21000, "speed": 32}, {"t": 21800, "speed": 55},
  {"t": 22500, "speed": 100},
  {"t": 23190, "effect": "explode", "speed": 100},
  {"t": 23950, "effect": "fire"},
  {"t": 25190, "speed": 55}, {"t": 27190, "speed": 35},
  {"t": 28500, "speed": 100},
  {"t": 29800, "effect": "explode"},
  {"t": 30600, "effect": "fire"},
  {"t": 31600, "speed": 40}, {"t": 32500, "speed": 12},
  {"t": 33600, "effect": "stop", "level": 0, "fade": 1000}
]}
```
then, on the beat: `{"light_show_cue": {"cue_run": "run"}}` - and the audio is
the only thing left to synchronise. The per-fixture strobe rates of the old
pre-show (19 unicasts) become `light_show_spread` on a strobe, or simply
different `index` values, and the white pops become draws.

## Reports

The chip reports every value (a Tuya dataReport, decoded by the converter into
the same keys, including `light_show_cue_slots` from build 43) after a
**unicast** write, after a `/get`, and when it changes
state on its own after a unicast started it (a duration ran out, a cue list
ended). Group frames never trigger reports: nineteen fixtures answering every
cue would take the airtime the next cue needs. After a group write the
published state is what was asked for, exactly as before.

```
zigbee2mqtt/<device>/get  {"light_show": ""}
```
answers with all of it, including `light_show_cue_count`. From build 45 the
answer comes in two messages, the second with the checksum of the loaded list and the
per-show settings; from build 50 in three, the third with the checksums of the stored
shows. So wait for the last of them: until then zigbee2mqtt shows what it remembers.

**When a frame is refused** (build 45) the lamp says why, in `light_show_error`,
if the frame was addressed to it alone. Nothing in a refused frame is applied.

| text | what to do |
|---|---|
| `none` | the last frame was fine |
| `message cut short` | send it again |
| `unknown setting ...` | the lamp runs an older build than the sender thinks |
| `value out of range: ...` | the setting it names |
| `bad cue entry N` | that entry, counted on the chip from 0 |
| `cue list incomplete from entry N` | upload it again |
| `slot N is empty` | upload and save the show first |
| `slot N could not be written or read` | upload and save it again |
| `no timer free` | try again; if it stays, restart the lamp |

## Health numbers (build 45)

The same cluster (0xEF00) has readable attributes that say how the lamp is doing.
`zigbee2mqtt/<device>/get {"health": ""}` reads them all into one `health` object
in the lamp's state; they are not separate entities in Home Assistant.

| attribute | in `health` | what it says |
|---|---|---|
| 4 | `last_restart` | 0 power cut; 1 to 0xDF a processor fault, its number + 1; 0xE0 a restart nobody announced (watchdog, reset pin); 0xE1 firmware update; 0xE2 reset with the switch; 0xE3 told to leave the network; 0xE4 the network code was stuck; 0xE5 the hub had not answered for long (build 47) |
| 5 | `uptime` | seconds since the start |
| 6 | `restarts` | starts in the life of the lamp; one that lasts less than a minute is counted with the next longer one |
| 7 | `faults` | how many of them were a fault, unannounced or stuck |
| 8 | `last_fault` | the reason of the last such one |
| 9 | `last_wipe` | why the lamp last lost its network and settings: 1 with the switch, 2 told to leave, 3 settings of another firmware found |
| 10 | `rejoins` | times it lost and found the network since the start |
| 11 | `undelivered` | messages nobody confirmed since the start |
| 12 | `channel_busy` | times the radio channel was not free since the start |
| 13, 14 | `timers_free`, `timers_free_least` | of the pool of 24, now and at the worst moment |
| 15, 16 | `program_checksum`, `program` | CRC-32 of the running program as computed at the start, and whether it is the one it was built with |
| 17 | `crystal_trim` | whether the radio crystal has a stored calibration; it is used even if it looks odd |
| 18 | `refused_as_old` | messages dropped since the start because their sender's counter had gone back |
| 19 | `route_searches` | times it looked for a new way through the network since the start |
| 20 | `not_acknowledged` | messages the next device did not confirm, after all retries, since the start |
| 21 | `out_of_buffers` | times there was no memory left for a message since the start |
| 22 | `hub_silent` | from build 47: seconds since the hub last answered |
| 23 | `hub_unanswered` | questions to the hub that got no answer since the start |
| 24 | `hub_way` | how its messages get there: 0 straight, else the short address of the neighbour that passes them on, 0xFFFE no way known |
| 25, 26, 27 | `hub_back_by_itself`, `hub_back_another_way`, `hub_back_after_new_start` | how often the hub was gone and came back, and after which step |
| 28 | `hub_ways_left` | how often it gave up a way, because it failed or needed too many tries; an outage of the hub adds a few |
| 29 | `hub_restarts` | times it restarted for the hub's sake; kept over a power cut |

Read by hand, ask for 4 to 11, 12 to 21 and 22 to 29 in three messages: the answer
has to fit one frame. A lamp whose program is damaged reports its version one lower than it
is, so that the same build is offered to it again.

## When the hub does not answer (build 47)

Every 20 to 28 minutes the lamp tells the hub whether it is on or off, and wants that
acknowledged. So the hub's picture of the lamp is never wrong for longer than that,
and the lamp knows whether it can be reached. If no acknowledgement comes:

1. It asks once more after a few seconds.
2. It sends by way of its best neighbours, one after the other. It stays away for
   twelve hours from a way that failed by itself. If several failed one after the other
   it was rather the hub: then for ten minutes, and for twelve hours only if they fail
   again after that. The network library by itself always sends straight to the hub if
   the two can hear each other at all, and returns to that every 15 seconds after it
   failed.
3. It forgets the message counters of its neighbours and its route, looks for a new
   one and announces itself. A hub that was set back to an older backup counts from a
   lower number, and is ignored until then. All this takes about two minutes.
4. After that it asks every 5 to 10 minutes. If it still hears the hub, a message or
   its link reports, it goes on trying other ways, and restarts after 45 to 67
   minutes. If it hears nothing for 20 minutes, the hub is most likely down: it leaves
   its ways alone and restarts only after 8 to 12 hours. It restarts only when it has
   been dark for five minutes, and stays dark.

A way over which the answer twice in a row took more than three seconds is left as well,
before it fails. After a start without any sign of a hub (the power came back first) the
questions of steps 1 to 3 are 30 to 157 seconds apart, so that a whole house does not
fill the air.

The code is in `light/moes_hub.c`, its tests in `tools/lamp_hosttest/test_hub.py` and
`test_hub_outage.py`. A house of 49 such lamps has been simulated: outages of a minute to
three days cost at most 55 questions, 55 searches for a route and 3 restarts in any
minute, and when the hub no longer heard the 16 lamps furthest from it, all of them had
found another way within an hour.

An update, a fault that gives its number, and step 4 no longer apply the start-up
settings (`StartUpOnOff`, start-up level and colour temperature): those are for the
power coming back. The lamp goes on as it was.

## The brightness curve (build 48)

How much light a brightness stands for is a setting of the lamp, `brightness_curve`
(attribute 0x0020 of cluster 0xEF00, one byte, kept in flash):

| value | what it does |
|---|---|
| `stock` (0) | as the lamps came from the factory, and as builds 36 to 47 behaved. The power follows the slider, but the white LEDs give nearly all their light at a third of it: the lowest level is 7 to 8 % of the light, a quarter of the slider already gives 71 %. |
| `even` (1) | equal steps look equal. The square root of the light grows evenly from 0.9 % at level 1 to full at 254. |

Light by the slider in Home Assistant, measured on a lamp with white 245 (2026-12-26):

| slider | 1 % | 5 % | 10 % | 25 % | 50 % | 75 % | 100 % |
|---|---|---|---|---|---|---|---|
| `stock` | 8 % | 19 % | 31 % | 71 % | 91 % | 95 % | 100 % |
| `even` | 1 % | 2 % | 3 % | 9 % | 27 % | 54 % | 100 % |

A full colour does the same with `even` (1, 2, 4, 11, 32, 62, 100 %); with `stock` it was
closer to the slider than the white (2, 6, 12, 27, 52, 77, 100 %).

`even` also turns a white down as one mix, so it keeps its tint; with `stock` a dimmed
white changes its tint a little.

* A level that is chosen by eye with one curve is wrong with the other. 75 % on
  `stock` (191) looks like 98 % on `even` (250), 20 % (51) like 79 % (200), 5 % (13)
  like 41 % (103).
* All lamps of a room need the same setting. A write to the group reaches them at once.
  Ask each one afterwards: zigbee2mqtt takes no notice of their answers, and shows the
  old setting for each lamp until then.
* A lamp that is wiped is back on `stock`.
* Light shows look the same with both: a level in a show always means the stock curve.
  Only a show that takes the lamp's own level (no `light_show_level`) follows the
  setting. It is as bright as the lamp was, but not darker than level 32 of that curve.
* A change is seen at once, and a fade that is running then jumps to its end. A colour
  loop and a Move end as well: the lamp stays where it is, or goes off if it was on its
  way there.

The curve is computed in `light/moes_dim.c` from a table measured on the bench
(2026-12-26), the setting lives in `light/tuyaLightCtrl.c`, the tests are
`tools/lamp_hosttest/test_curve.py`.

## Wire format

Command 0x00/0x01 (dataRequest/dataResponse), payload `seq u16 BE` then
repeated `dp u8, type u8, len u16 BE, data`. Values are folded big-endian from
1 to 4 bytes. 0x03 (dataQuery, no payload) is answered with 0x02 (dataReport,
same layout, compact 1/2-byte values).

**The report must carry the server-to-client direction bit.** zigbee-herdsman
keeps dataRequest and dataQuery in the cluster's `commands` and dataResponse,
dataReport and the status reports in its `commandsResponse`, and picks the
table from that bit. With the wrong bit the report is delivered as an undecoded
`raw` frame and zigbee2mqtt publishes nothing, with no error logged anywhere.
Build 36 had it backwards and build 37 fixed it. Datapoint ids: `light/moes_fxwire.h`.
The exact parser and report encoder run on the host in
`tools/fxwire_hosttest`; the timing maths in `tools/fxrate_hosttest`.
