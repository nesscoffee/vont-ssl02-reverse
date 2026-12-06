# ESPHome config

`ssl02.yaml` is the main config. `ssl02-uart-probe.yaml` was used for probing the UART. Copy `secrets.yaml.example` to `secrets.yaml` and fill it in. For flashing and OTA, see [docs/flashing.md](../docs/flashing.md).

## The `on_boot` UART fix

Without the `on_boot` lambda at the top of both configs, ESPHome sends to the Telink fine but never receives anything back. LibreTiny's `Serial` enables the UART RX interrupt in `beginPrivate()`, then `configure()` calls `UART_Init`, which turns it off again. Reading the registers showed `IER=00000000` before the fix and `IER=00000001` after it, and replies from the Telink started arriving right away.

The lambda runs at priority 700, after UART setup, and re-enables the receiver and the RX interrupt (`ERBI`). `includes_c` with `<ameba_soc.h>` is needed so the SDK functions link with C linkage. LibreTiny itself isn't patched. If you use UART0 on another LibreTiny/AmbZ project and get no RX, this is probably why.

## Controls

The entities marked "(requested)" show the last value ESPHome sent. Nothing is read back from the Telink yet, so changes made with the physical buttons won't show up.

- **Strip**: power, brightness and color. Changing these keeps whatever mode you were last in.
- **Telink mode**: `00` legacy RGB, `01` Microphone, `02` Color, `03` Scene, `04` DIY. For plain RGB, use Color. Changing the mode won't turn the strip on.
- **Telink scene**: picks preset 1–16 and switches to Scene mode.
- **Microphone sensitivity**: 0–100. Changing it also switches the tracked mode to Microphone (`01`), because that's what the hardware does.
- **Music auto-color** (Off/On) and **Music behavior** (Dynamic/Calm) only do something in Microphone mode.

## DIY effects

1. Pick a **DIY style**: Fade, Jump, Twinkle or Combo.
2. Set **DIY speed** between 2 and 100. 50 is a good starting point. The units are unknown.
3. Type the **DIY colors** as hex, e.g. `FF0000 0000FF` for red and blue. You can use 1 to 10 colors with one space between them, in upper or lower case. Don't use `#`, commas, extra spaces or black (`000000`).
4. Press **Apply DIY effect**. It sends the whole 122-byte DIY block (unused slots are zeroed) and switches to mode 4 in the same packet.
