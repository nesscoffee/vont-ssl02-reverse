# Vont SSL02 reverse engineering

Local control for the Vont SSL02 RGB LED strip controller. The Wi-Fi chip now runs ESPHome (via LibreTiny), so the strip works without the Vont cloud.

## Hardware

![Vont SSL02 controller PCB](./docs/images/cpcb.jpg)

The board has two microcontrollers:

1. Realtek RTL8710BN (AmebaZ): the Wi-Fi chip. This is the chip that was reflashed with ESPHome.
2. Telink TLSR8250: drives the RGB MOSFETs and handles the microphone, buttons and BLE. Its factory firmware is left untouched; ESPHome just talks to it over UART0.

```text
+--------------------+        UART0 (115200 8N1)        +--------------------+
| Realtek RTL8710BN  |  PA23 (TX) ---------> (RX)       |  Telink TLSR8250   |
|   (Runs ESPHome)   |  PA18 (RX) <--------- (TX)       | (LEDs, Mic, Btns)  |
+--------------------+                                  +--------------------+
          |
    UART2 | PA30 (TX) / PA29 (RX)
          v
  USB-UART Adapter (Serial flashing & logs; leave VCC disconnected!)
```

- UART0 (`PA23` TX, `PA18` RX, 115200 8N1) is the link between the two chips. It was recovered from the original Realtek firmware and confirmed by getting valid replies from the Telink.
- UART2 (`PA30` TX, `PA29` RX) is for flashing (1500000 or 460800 baud in ROM mode) and for ESPHome logs at 115200.

See [docs/flashing.md](docs/flashing.md) for download mode, backups, the system-data fix and OTA.

## What works

All of this has been tested on a real strip:

- Power on/off, RGB color and brightness (1–100) from the normal ESPHome light entity. Red, green, blue and cyan were checked visually. A brightness of 0 gets clamped to 1, and the Telink stores `value - 1` internally.
- Modes: `00` legacy RGB, `01` microphone, `02` color, `03` scene, `04` DIY.
- Microphone sensitivity (0–100), music auto-color on/off, and Dynamic/Calm music behavior.
- All 16 scene presets. They were extracted from the Telink flash and are combinations of Jump, Fade and Twinkle at different speeds.
- DIY effects: Fade, Jump, Twinkle or Combo, speed 2–100, with 1 to 10 colors (no black).
- The physical buttons still work, since they're handled by the Telink directly.
- OTA updates through ESPHome (uncompressed, MD5 checked; compressed OTA fails, see [flashing.md](docs/flashing.md#ota-updates)).

The SWire tool in [`tools/telink-swire/`](tools/telink-swire/) was used to read the full 512 KiB TLSR8250 flash. It also has write and erase commands, but only reading has been tested.

## The `AA 55` protocol

Every packet starts with `AA 55`, then a big-endian length and sequence number, a flags byte, a command byte, the payload, and a checksum:

```text
AA 55 | total_length (2B, BE) | sequence (2B, BE) | flags (1B) | command (1B) | payload (N B) | checksum (1B)

total_length = payload_length + 9
checksum     = (sum(all preceding bytes) & 0xFF) ^ 0x33
```

Requests use flag `0x80` and replies use `0x40`. The commands that matter for lighting are `0x82` (read all properties), `0x83` (set properties) and `0x91` (read the MCU version).

The payload of `0x83` is a list of records, each `[ID (2B BE)] [type (1B)] [value]`:

| ID | Type | What it is | Value |
|---|---|---|---|
| `0001` | `09` | Power | `00` off, `01` on |
| `0002` | `01` | Mode | `00` legacy RGB, `01` microphone, `02` color, `03` scene, `04` DIY |
| `0003` | `01` | Mic sensitivity | `00`–`64` (0–100) |
| `0004` | `01` | Scene preset | `01`–`10` (1–16), see [`scene-presets.json`](docs/telink/scene-presets.json) |
| `0005` | `08` | Timer | 6 bytes: `week_mask`, `start_BE16`, `end_BE16`, `state`. Decoded (see [timer](docs/telink/payload-decoding.md#timer)), but not exposed in ESPHome |
| `0006` | `05` | RGB color | `00 R G B` |
| `0007` | `01` | Brightness | `01`–`64` (1–100), stored internally as 0–99 |
| `0008` | `01` | Music auto-color | `00` off, `01` on |
| `0009` | `01` | Music behavior | `01` Dynamic, `02` Calm |
| `000A` | `08` | DIY effect | 122 bytes: style, speed, then 30 slots of `00 R G B` |
| `000B` | `09` | ? | The Telink always resets it to `0` and saves it. No idea what it's for |

For example, this turns the strip on in legacy mode, sets it to red and sets brightness to 25 (sequence 0):

```text
AA 55 00 1C 00 00 80 83 00 01 09 01 00 02 01 00 00 06 05 00 FF 00 00 00 07 01 19 64
```

## Known limitations

- ESPHome doesn't read anything back from the Telink. The controls show the last value sent, so changes from the physical buttons don't show up (they do on the lights).
- Scene, DIY and music settings aren't restored after a reboot. The light comes back in mode `00`.
- Selecting mode 4 by itself doesn't reload a DIY palette that was overwritten; press Apply DIY effect again.
- There are no ACK checks or retries on the UART link.
- `000B`'s purpose is unknown.

## Notes

- The ESPHome build is tight on space: 478,508 of 479,232 bytes of flash (99.8%).
- Vendor firmware dumps are not included.

## License

MIT, see [LICENSE](LICENSE).
