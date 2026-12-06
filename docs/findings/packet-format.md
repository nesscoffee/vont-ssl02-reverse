# How the packet and payload are formed

Each packet wraps a payload. The packet (starting with `AA 55`) handles
framing, sequencing and the checksum; the payload is the list of properties to
change.

## Notation

All three of these are the same bytes:

```text
AA 55 00 09 00 00 80 82 39
AA5500090000808239
AA55 | 0009 | 0000 | 80 | 82 | 39
```

## Outer packet layout

Offsets start at 0. Numbers are hex unless noted.

| Offset | Bytes | Field | Evidence |
|---|---:|---|---|
| 0–1 | 2 | Magic `AA 55` | Builder halfword store and independent parser comparison |
| 2–3 | 2 | Total packet length, big-endian | Builder adds 9 to payload length, swaps/stores it at 080586C4–080586EE; parser decodes it |
| 4–5 | 2 | Sequence number, big-endian | Counter load/swap/store at 080586FC–08058708; response matching in 08057F80 |
| 6 | 1 | Flags | Builder arguments become flag bits at 08058712–08058734 |
| 7 | 1 | Command | Command byte stored at 0805870C–08058710 |
| 8 onward | variable | Payload | Builder copies the caller's bytes at 08058738–08058746 |
| Last | 1 | Checksum | Function 08057E36; final checksum store at 0805875C–08058760 |

## Decoding the lighting payload

```text
00 01 09 01                power ON
00 01 09 00                power OFF
00 02 01 00                mode 00: legacy steady RGB
00 02 01 01                mode 01: microphone
00 02 01 02                mode 02: steady color used by the physical button
00 03 01 64                microphone sensitivity 100
00 06 05 00 FF 00 00       RGB red
00 06 05 00 00 FF 00       RGB green
00 06 05 00 00 00 FF       RGB blue
00 06 05 00 00 FF FF       RGB cyan
00 07 01 19                brightness 25
```
