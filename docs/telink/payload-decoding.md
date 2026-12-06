# Lighting payload decoding

## Decoder path

`000073B8` recognizes AA55, reads BE16 length and command at offset 7, then
decodes command 83 records starting at offset 8. Type 01 consumes one value
byte; 05 consumes a BE32 value; 08 consumes a BE16 byte count followed by that
many bytes; 09 consumes one boolean byte. IDs are BE16. It calls `0000839C`,
`000085B0`, `00008060`, or `00007FCC` respectively with origin flag 1.
`00004390` has the parallel route with flag 0. It's unknown what
feeds it (maybe BLE). Both end up in the same handlers.

`00007C18` builds the 177-byte state report covering all 11 property IDs/types.

## Recovered property map

| ID | Type | Meaning | Where |
|---|---|---|---|
| 0001 | 09 | Power 0 off / 1 on | 00007FCC; off calls channel output with zeros |
| 0002 | 01 | 0 legacy RGB, 1 microphone (music), 2 color, 3 scene, 4 DIY | 0000839C branches and diagnostic strings for 1–4; 0 confirmed on the strip |
| 0003 | 01 | Microphone sensitivity | 0000839C stores state+0C and computes thresholds |
| 0004 | 01 | Scene number, intended 1–16 | 0000839C loads table+(value−1)*122 |
| 0005 | 08 | Six-byte timer structure | 00008060 |
| 0006 | 05 | RGB in low 24 bits of BE32: 00 R G B | 000085B0 shifts/stores R, G, B |
| 0007 | 01 | Brightness; UART values 1–100 map to internal 0–99 | 0000839C subtracts 1, then indexes a 100-entry halfword table |
| 0008 | 01 | Music auto-color switch, 0 off / 1 on | 0000839C stores state+0E; matching diagnostic labels |
| 0009 | 01 | Music behavior, 1 Dynamic / 2 Calm | 0000839C stores state+0D; matching diagnostic labels |
| 000A | 08 | DIY effect: style, speed, color entries | 00008060 and 00007E88 |
| 000B | 09 | Handler forces stored value to zero and persists; product purpose unknown | 00007FCC |

Sensitivity thresholds are signed 16-bit values `3050−25*s` and `−3050+25*s`
for byte sensitivity s (literals at 8584/8590).

## Scene selection

Mode 3 loads a scene from flash `00010794 + (scene−1)*7A`. On entering mode 3,
an out-of-range stored scene is reset to 1. A direct write to 0004 has no such
range check, so keep values within 1–16.

Example: select scene mode, then preset 1:

```text
00 02 01 03  00 04 01 01
```

Preset 1 is style Jump, speed 100; preset 2 is Jump, speed 1.

## DIY effect structure

Property 000A is copied to state `00845EBC+11`, then passed to `00007E88`.

| Offset in variable data | Meaning |
|---|---|
| 0 | Style: 1 Fade, 2 Jump, 3 Twinkle, 4 Combo (names from the firmware's debug strings) |
| 1 | Speed byte |
| 2–121 | 30 color slots, 4 bytes each: `00 R G B` |

The loader initially examines only the first ten slots, testing the R/G/B
bytes and copying nonblack entries at their original offsets. The Fade branch
then processes thirty slots.

## Timer

`0005` carries six bytes:

```text
week_mask  start_BE16  end_BE16  state
```

Bits 0–6 of `week_mask` select weekdays, and bit 7 is labelled "once" in the
firmware. The setter splits start and end into hours and minutes (dividing by
60), stores the state, and swaps the two times when the state is 0. `000003E0`
compares the clock against these fields, switches power and sends state updates.

Not worked out yet: which bit is which day, what a time of zero means, how the
clock is synchronized, and exactly how "once" behaves.

## Music examples

Switch to microphone mode, then set the music options:

```text
00 02 01 01   # Microphone mode
00 08 01 01   # Auto-color on
00 09 01 01   # Dynamic
00 09 01 02   # Calm (alternative)
```
