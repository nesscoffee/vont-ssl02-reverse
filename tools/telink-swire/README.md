# ESP32 Telink SWire programmer

ESP-IDF firmware that turns an ESP32 into a Telink SWire programmer for TLSR825x and TLSR826x chips. This is what was used to dump the TLSR8250 flash in the Vont SSL02.

The ESP32 drives SWire on one open-drain GPIO using the RMT peripheral. A second open-drain GPIO can optionally be used to reset the target. You control it through a small text shell over the ESP32's UART (115200 baud).

## Wiring

- SWire / SWS: GPIO4 by default, through a series resistor of around 750 Ω. Change the pins with `pin swire <gpio>` and `pin sws <gpio>`.
- Reset: not used by default. Set it with `pin reset <gpio>`.
- GND: a common ground between the ESP32 and the target is required.

If the target board has no pull-up on SWire, add one (4.7–10 kΩ to the target's IO voltage). The IO levels of both chips need to be compatible.

The SSL02 dump was done with an ESP32-C6.

## Build and flash

```sh
idf.py set-target <your esp32 variant>
idf.py build flash monitor
```

Type `help` in the monitor to list the commands.

## Host script

`tools/telink_swire.py` drives the shell from a PC (it needs `pyserial`):

```sh
python tools/telink_swire.py --port /dev/ttyUSB0 flash-id
python tools/telink_swire.py --port /dev/ttyUSB0 flash-dump dump.bin
```

The SSL02 factory dump was taken with:

```sh
python3 tools/telink_swire.py --port /dev/ttyACM0 flash-dump --reset 0 --no-cpu-stop telink_tlsr8250_factory.bin
```

It also has `flash-read`, `flash-write`, `flash-erase`, `raw`, `read` and `write`. Only the read commands have been tested on the SSL02. Be careful with `flash-write` and `flash-erase`, because they can wipe the Telink's factory firmware.
