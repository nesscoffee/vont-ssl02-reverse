# Flashing and recovery (RTL8710BN)

## Wiring

Connect a USB-UART adapter to the Realtek's UART2:

| Adapter | SSL02 |
|---|---|
| RX | PA30 (TX) |
| TX | PA29 (RX) |
| GND | GND |

## Entering download mode

1. Connect TX2 (PA30) to GND.
2. Reset the chip: briefly connect CEN to GND, or unplug the 12 V supply and plug it back in.
3. Release TX2. The chip is now in download mode.

To boot normally afterwards, make sure PA30 isn't held low and reset again.

The ROM talks at 1500000 baud. With ltchiptool, the normal read path stalled in a RAM helper on this board. Calling `AmbZTool.flash_read(offset, length, hash_check=False)` directly at a fixed 460800 baud worked. That skips the tool's own hash check, which is why the second read and comparison matter.

## System-data sector (0x9000)

On this unit the system-data sector at `0x9000` had an invalid OTA2 address (`FFFFFFFF`) and switch value (`FFFFFFFE`). ESPHome's OTA needs OTA2 at `08080000`. Only the first 8 bytes of the sector were changed:

```text
offset 0x9000: 00 00 08 08   OTA2 address 08080000 (little-endian)
offset 0x9004: FF FF FF FF   switch
```

The rest of the 4096-byte sector (flash config and calibration) was left untouched. The firmware went at `0xB000`, and both regions were read back to confirm the write. Don't write a UF2 file to `0xB000` as raw bytes: a UF2 is an upload container, not a flash image.

## "FLASH Calibration Fail"

The board prints `FLASH Calibration Fail` at boot and then starts ESPHome normally. The calibration fields at `0x9020` onward were already erased (`FF`) in the original backup, and the sector fix above left them alone.

## OTA updates

After the first serial flash, updates go over the network. Compressed OTA fails on this LibreTiny build: the upload goes through but the final MD5 check fails with `End error: 7`. Don't turn off MD5 validation to get around it. LibreTiny can switch the boot slot before checking the MD5, so a failed upload may still have changed flash.

Uncompressed OTA worked every time. The way used here was to turn compression off in ESPHome's OTA client from Python:

```python
from pathlib import Path
from esphome import espota2

espota2.CLIENT_FEATURE_SUPPORTS_COMPRESSION = 0
espota2.CLIENT_FEATURE_SUPPORTS_DEFLATE = 0
result = espota2.run_ota(
    "vont-ssl02.local", 8892, None,
    Path("esphome/build/vont-ssl02-controls/.pioenvs/vont-ssl02/firmware.uf2"),
)
assert result[0] == 0, result
```

Run it with the same Python environment ESPHome is installed in, after `esphome compile esphome/ssl02.yaml`. Replace `vont-ssl02.local` with the device's IP if mDNS doesn't work. The third argument is the OTA password.
