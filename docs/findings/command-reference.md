# UART command reference

All addresses refer to the Realtek image, with the Thumb bit removed from handler pointers. Everything here was checked in the disassembly; anything uncertain is marked as inferred or unknown.

## Incoming command registrations

| ID | Handler | What it does |
|---|---|---|
| `01` | `08058DD8` | `mcu_set_cfg_proc`; reads payload byte at packet+8; forwards application callback and emits empty ACK. Full config enum unknown. |
| `02` | `08058E28` | `mcu_get_netstat_proc`; builds up to three response bytes via application callback. |
| `03` | `08058E80` | `mcu_set_pid_proc`; application callback; full schema unknown. |
| `04` | `08058E9E` | `mcu_run_test_proc`; forwards callback; empty ACK. |
| `05` | `08058EBC` | `mcu_set_reboot_proc`; forwards callback; empty ACK. |
| `06` | `08058F1C` | `mcu_set_factory_proc`; full schema unknown; purpose only from the handler name. |
| `07` | `08058F3A` | `mcu_get_macver_proc`; zeroes a 16-byte response then calls application callback; replies with 16 bytes. |
| `08` | `08058F92` | `mcu_report_all_itlv_proc`; copies opaque property data, minimum 4 bytes, to all-properties cache; empty ACK. |
| `09` | `08059052` | `mcu_get_time_proc`; zeroes response storage and requests callback data; replies with 10 bytes. |
| `0A` | `080590DE` | `mcu_set_baud_proc`; one-byte status ACK (0 success, 1 failure) through callback result. This build has no app-table entry and replies failure; no runtime baud change. |
| `0B` | `08059148` | `mcu_set_sn_proc`; full schema unknown; purpose only from the handler name. |
| `0C` | `08059182` | `mcu_heartbeat_proc`; empty ACK. |
| `0D` | `080591B8` | `mcu_set_server_proc`; application callback; one-byte result reply. |
| `10` | `080592E4` | `mcu_get_productid_proc`; response buffer initialized from compiled default, callback can replace; capacity 32 payload bytes (length initially 33 then minus 1). |
| `11` | `08059334` | `mcu_get_sn_proc`; zeroed response, same capacity/length mechanism as product ID. |
| `13` | `080593A6` | `mcu_report_ver_proc`; forward payload through callback; empty ACK. Application decoder requires exactly 9 bytes: two big-endian 32-bit words then one byte; meanings of the two words and tag remain unlabeled. |
| `15` | `0805927C` | `mcu_get_configmode_proc`; full schema unknown; purpose only from the handler name. |
| `16` | `080591E0` | `mcu_set_ap_prefix_proc`; application callback; one-byte result reply. |
| `79` | `0805923E` | `mcu_set_ssid_paaswd`; application callback; one-byte result reply. Credential schema not recovered. |
| `81` | `080593F4` | `mcu_report_stat_proc`; property records, minimum 4 bytes; callback, cache update, empty ACK. |

## Incoming response registrations

| ID | ACK handler | What it does |
|---|---|---|
| `82` | `0805944C` | `ack_wifi_get_stat_proc`; copies payload (minimum 4 bytes) to all-properties cache; forwards application callback. |
| `83` | `08059562` | `ack_wifi_set_ctrl_proc`; minimum 4 bytes before forwarding payload to application callback. |
| `84` | `08059592` | `ack_wifi_set_netstat_proc`; log and return 1. |
| `86` | `080595BC` | `ack_wifi_reset_mcu_proc`; log and return 1. |
| `87` | `080595DA` | `ack_wifi_set_time_proc`; log and return 1. |
| `8C` | `08059618` | `ack_wifi_test_result_proc`; log and return 1. |
| `8D` | `08059636` | `ack_wifi_set_update_proc`; forwards application callback if present. |
| `8F` | `0805966A` | `ack_wifi_cloud_err_proc`; forwards application callback if present. |
| `91` | `08059694` | `ack_mcu_ver_proc`; forwards application callback if present. Shared application version decoder `0804D7FC` requires 9 bytes: BE32 word0, BE32 word1, tag byte. |
| `04` | `080596C0` | `ack_mcu_run_test_proc`; log and return 1. |

## Outgoing application messages

| ID | Sent from | Payload |
|---|---|---|
| `82` | `0804EF9C`: `FUN_0804e418(...,0x82,0,NULL)` after UART thread startup | Empty; state query inferred from registered `ack_wifi_get_stat_proc` response. |
| `83` | `0804E180`: `set_properties`, local target branch | Opaque cloud property bytes copied unchanged. The Realtek side doesn't define the lighting IDs; they're decoded from the Telink side in [payload-decoding.md](../telink/payload-decoding.md). |
| `84` | `0804CF30`: `FUN_0804f980(1,0x84,2,&local_c)` | First byte new network state; second `DAT_10005556`. Caller distinguishes state 3 Wi-Fi-connected and 4 cloud-connected. |
| `87` | `0804E41E`: `FUN_0804f980(1,0x87,len,buffer)` | 8 bytes: 32-bit big-endian time (probably; inferred) converted from input /1000, 32-bit big-endian signed timezone minutes ×60. Optional extension produces 17 bytes; extension semantics not recovered. |
| `8D` | `0804DB06`: after firmware download/MD5 path | 5 bytes: big-endian 32-bit version and one byte from update type. |
| `8E` | `0804E180`: nonzero target branch | 6-byte prefix decoded from text target plus opaque property bytes. No ACK handler registered here. |
| `91` | `0804E350`: cloud connected branch | Empty; MCU version query from response handler identity. |

## Upgrade command family

`0x08053E14` registers command handlers `E0→08053B2C`, `E1→08053C02`, `E2→08053CBA`, `E3→08053D3C`, and response `E3→08053DA8`.

| ID | Handler | Payload |
|---|---|---|
| `E0` | `08053B2C`, `mcu_req_upgrade_start_proc` | Request requires total packet length `0x0B`; payload is 16-bit big-endian sector size. Reply is 24 bytes including firmware metadata/digest; fields not fully labeled. |
| `E1` | `08053C02` → `080539F8` | Request requires length `0x0B`; payload is 16-bit big-endian 1-based chunk index; `FFFF` special case. Response begins with same big-endian index followed by flash sector data. |
| `E2` | `08053CBA`, `mcu_report_upgrade_result_proc` | Reads payload byte 0; empty reply; invokes upgrade completion callback. |
| `E3` | `080539D4`, `080539F8`, `08053C02`; registered only in upgrade startup | Single-byte outgoing upgrade status: observed `05` allocation failure and `03` invalid requested index. Incoming give-up handler `08053D3C` replies with byte `01` then invokes completion callback; ACK handler `08053DA8` requires a one-byte payload and tests for `01`. |