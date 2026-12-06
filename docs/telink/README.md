# Telink TLSR8250 firmware notes

## The dump

- File: `telink_tlsr8250_factory.bin`. Not included since it's vendor firmware. Dumped with [`tools/telink-swire/`](../../tools/telink-swire/).
- Size: 524288 bytes (512 KiB).
- SHA-256: `7da2bfc2287228a7d76a708c8f53dada9ab1965f5e8814d9e61f219dee1d75e2`.
- Ghidra language: `Telink_TC32:LE:16:default`, little endian, 32-bit addresses. The `16` in the name does not mean 16-bit pointers.
- The header has `KNLT` at offset 0x8 and LE32 `000128C4` at offset 0x18.
- 00020000–0003FFFF and 00050000–0006FFFF are all FF. The 64 KiB blocks at 00040000 and 00070000 are almost empty too (4 and 7 non-FF bytes).

Ghidra puts MSP430 labels on some addresses (`P1IN`, `DMA0CTL`, interrupt vectors at FFC0–FFFE). Ignore them, they're wrong for this chip.

## Map

| Address | Role |
|---|---|
| 000073B8 | AA55 command dispatcher, including 82/83/91 |
| 00004390 | Parallel AA55 dispatcher using the same lighting handlers |
| 00007C18 | Reports all 11 property IDs/types (state report) |
| 00007FCC | Boolean power/reset-property handler |
| 0000839C | Mode, scene, brightness, sensitivity, music settings |
| 00008060 | Timer and DIY variable-data handler |
| 000085B0 | RGB word handler |
| 00007E88 | Loads scene/DIY effect into rendering state |
| 00006020 | Physical buttons; brightness levels 1/25/50/75/100 |
| 0000861C / 0000658C | RGB values passed into three channel register writes |
