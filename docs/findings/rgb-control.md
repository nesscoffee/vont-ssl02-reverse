# How app commands reach the UART

## Cloud to UART path

| Address | Code | What happens |
|---|---|---|
| `0x0804EF9C` | `(**(code **)(sdk + 0x28))(0,0,0x804e181)` | Registers cloud event 0 to the Thumb callback `0x0804E180`. |
| `0x0804E180` | `if (param_2 == 0) FUN_0804e418(...,0x83,param_4 & 0xffff,param_3)` | Local property writes forward the caller's byte buffer unchanged as command `83`. The property IDs themselves are decoded in [payload-decoding.md](../telink/payload-decoding.md). |
| `0x0804E180` | Convert `param_2` with `FUN_0804e5e4`, copy 6 bytes, append `param_3`, send `0x8e` with length `param_4+6`. | Same write with a 6-byte prefix in front. The prefix probably addresses a different target (unverified). |
| `0x0804E418` | `FUN_0804f980(1,param_2,param_3,param_4)` | Queues an outgoing type 1 message with the given command and payload. |
| `0x0804F980` | `local_2c = CONCAT22((short)param_3,param_2)` and copied payload | The queue keeps the command, length and bytes as-is. |
| `0x0804FB4A–0x0804FB56` | Load command/length/payload; `bl 0x08058dba`. | The UART thread picks up the queued message. |
| `0x08058DBA` | `FUN_08058648(command,NULL,1,0,0,payload,length,0x08058b8d)` | Property writes go to the serializer with type 1 and no fixed sequence number. |
