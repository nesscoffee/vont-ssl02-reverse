# ESPHome Telink controls (2026-11-04)

## Controls added

- Telink mode: legacy RGB, Microphone, Color, Scene, DIY.
- Telink scene: all 16 presets, labelled with style and speed.
- Music auto-color and Dynamic/Calm behavior.
- DIY style (Fade/Jump/Twinkle/Combo), speed 2–100, and 1–10 colors (no black).
  Enter colors as `FF0000 0000FF`, then press Apply DIY effect.

The strip's power, RGB and brightness controls work the same as before.

Selecting a scene switches to mode 3. Applying DIY sends the full 122-byte
structure and switches to mode 4. Changing the DIY fields doesn't send anything
until Apply is pressed. Power is separate, so applying a scene or DIY won't turn
the light on.

## Build size

- Flash: 478508 / 479232 bytes (99.8%), 724 bytes free.
- RAM: 37380 / 262144 bytes.
- UF2: 957952 bytes, SHA-256 `857d172d0eaed552600691a798f4b6b342bf2fd813f2024822bd01d837efdaa4`.
