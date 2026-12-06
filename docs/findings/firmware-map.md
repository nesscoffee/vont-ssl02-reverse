# Firmware and analysis map

## Artifact and memory layout

| Address | Evidence | Meaning |
|---|---|---|
| `08000000` | Header bytes `99 99 96 96 3f cc 66 fc 94 0d 00 00 20 00 00 08`; code at +20 | Initial image with encoded load address `08000020`, size `0d94` (header layout inferred) |
| `0800b000` | ASCII `81958711`, LE size `00063110`, LE destination `0800b020` | Main flash image payload begins `0800b020`; next image at `0806e130` (load layout inferred) |
| `0800b020–0806e12f` | Header size plus destination; code inspected at UART/application addresses | Flash-executed application/data (inferred from absolute pointers) |
| `0806e130` | ASCII `81958711`, LE length `1730`, LE destination `10005000` | Initialized RAM image header; payload `0806e150–0806f87f` (RAM destination inferred) |
| Runtime `10005000–1000672f` | `flash_source = 0806e150 + (runtime_address - 10005000)` | Recovered RAM initial values (inferred); not mapped as a separate Ghidra block |
| Runtime `10005748` → source `0806e898` | Command IDs plus odd Thumb callback pointers; code at `0804e10c` scans 14 entries | Application UART dispatch table (RAM placement inferred) |
| Runtime `10005a1c` → source `0806eb6c` | Zeroed buffer fields, period `0064`, self-referential list-tail pointers | UART low-level state (inferred from access offsets) |
| `000475bc` | UART driver literal points here | ROM UART device table; **not** `080475bc` |
| `40040000` | TX/RX pinmap triples in flash | Hardware UART peripheral |

## Important functions

| Address | Name / role | Evidence |
|---|---|---|
| `0804ef9c` | Application entry | Initializes serial, callbacks, service and boot request |
| `0804e064` | UART read task | Serial read to ring buffer; Thumb entry pointer `0804e065` |
| `0804e0c4` / `0804e0f4` | Low-level read / write callback | Connected through `0804fc04` to packet stack |
| `0804e10c` | Application command callback | 14-entry dispatch scan at runtime `10005748` |
| `0804e180` | Cloud set-properties callback | Opaque properties to command `83` or routed `8e` |
| `0804e418` / `0804f980` | Queue outgoing application command | UART high-level message type 1 |
| `0804faa0` | UART service thread body | Poll RX/TX/sync; dispatch queued messages |
| `0804fc04` | UART high-level init | Installs period/read/write and command handlers |
| `08051c94` / `08051d94` / `08051e28` | Serial init / baud / format | Selects TX/RX index, 115200 and 8N1 |
| `080539d4` | Upgrade status command E3 | One-byte upgrade code, not RGB |
| `08057d2c` / `08057d84` | Sync update / completion | Bind sequence to app token; construct deferred response |
| `08057e28` | Callback lookup | Walk nodes comparing command at +8 |
| `08057e36` | `vont_uart_checksum` | Byte sum XOR 0x33 |
| `08057e50` | RX buffer resizing | Guard requested growth > 512; realloc/copy |
| `08057f80` | `vont_uart_dispatch_frame` | Request/response lists and sequence correlation |
| `080581a0` | Packet parser body | Magic, length, checksum and dispatch |
| `08058308` | `vont_uart_poll_rx` | RX accumulation and idle handling |
| `08058560` | Parser setup wrapper | Loads buffer, branches `080581a0` |
| `0805857c` | Deferred response timeout | 50-iteration counter |
| `08058648` | `vont_uart_build_packet` | Serializes frame, queues node |
| `08058802` | `vont_uart_poll_tx` | Write callback, three sends, delay 400 |
| `0805890c` / `0805898c` | Request / ACK callback registration | Linked-list nodes per command |
| `08058a2c` / `08058a42` | Install IO callbacks / period | Stores runtime state |
| `08058c20` | Property cache processing | Generic typed records; no RGB names recovered |
| `08058d8c` / `08058dba` | Reply wrapper / outbound request wrapper | Reuse received command/sequence / type1 new request |
| `0805970c` | Generic MCU callback registration | Enumerates protocol command/ACK handlers |
