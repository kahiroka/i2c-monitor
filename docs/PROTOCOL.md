# USB protocol

The device is a USB CDC-ACM serial port; the baud rate is ignored. The host sends **one command per
line**. The device answers each command with **one JSON line**. Captured events are sent as **binary
frames** (or JSON lines, if selected), interleaved with replies on the same stream.

Open the port with DTR asserted: the device streams only to a connected host.

## Commands

You can send a command as JSON or in text form:

```
{"cmd":"SET_REGISTER","id":7,"reg":16,"value":4660,"size":2,"access":"ro"}
SET_REGISTER reg=0x10 value=0x1234 size=2 access=ro
```

* **Text form.** `key=value` pairs. Numbers can be decimal, `0x` hex or `0b` binary. `true`/`false`
  are booleans. `a,b,c` is a list.
* **`id`.** Optional, any integer. It is echoed in the reply so you can match replies to requests.
* **Unknown keys** are rejected, so a typo never silently does nothing.
* **Maximum line length** is 4 KiB.

A successful reply has `"ok":true`. A failed one looks like this:

```
{"id":7,"ok":false,"cmd":"SET_MODE","error":"invalid mode (disabled|monitor|target|monitor+target)"}
```

### Overview

| Command | Parameters | Reply |
|---------|------------|-------|
| `PING` | – | `uptime_ms` |
| `HELP` | – | `commands`: name → usage |
| `GET_INFO` | – | firmware/hardware info (see below) |
| `GET_STATUS` | – | mode, capture state, counters, errors, target state, bus levels |
| `SET_MODE` | `mode` = `disabled` \| `monitor` \| `target` \| `monitor+target` | `config` |
| `SET_ADDRESS` | `address` 0–127, [`enabled`], [`general_call`] | `config` |
| `SET_CONFIG` | any configuration key (below) | `config` |
| `GET_CONFIG` | – | `config` |
| `START_CAPTURE` | [`clear`=true], [`stream`], [`format`=`bin`\|`json`] | capture state |
| `STOP_CAPTURE` / `PAUSE_CAPTURE` / `RESUME_CAPTURE` / `CLEAR_CAPTURE` | – | capture state |
| `GET_CAPTURE` | [`max`=256], [`format`=`json`\|`bin`] | events (taken out of the buffer) |
| `SET_STREAM` | `enabled`, [`format`] | capture state |
| `SET_REGISTER` | `reg`, [`value`], [`size`], [`access`], [`flags`], [`seq`], [`reset`] **or** `regs`=[…] | `register` |
| `GET_REGISTER` | [`reg`] | `register` + `defined`, or `registers` (all defined) |
| `DELETE_REGISTER` | `reg` | – |
| `CLEAR_REGISTERS` | – | undefines all registers |
| `RESET_REGISTERS` | – | restores reset values, rewinds sequences |
| `SET_COMMAND` | `code`, `response`=[bytes, ≤32] | – |
| `DELETE_COMMAND` | `code` | – |
| `CLEAR_COMMANDS` | – | – |
| `GET_COMMANDS` | – | `commands`: [{`code`, `response`}] |
| `SET_TRIGGER` | [`enabled`], [`event`], [`addr`], [`rw`], [`data`], [`data_mask`] | `trigger` |
| `GET_TRIGGER` | – | `trigger` |
| `CLEAR_ERRORS` | – | resets error counters and latched flags |
| `RESET` | `type` = `reboot` (default) \| `soft` \| `bootloader` | sent before the reset |

`RESET type=soft` restores the default configuration and clears registers, commands, trigger and
capture without rebooting. `bootloader` reboots into the USB mass-storage bootloader.

### GET_INFO

```json
{"id":1,"ok":true,"cmd":"GET_INFO","name":"rp2350-i2c-monitor","version":"1.0.0","protocol":1,
 "mcu":"RP2350","sys_hz":125000000,"sda_pin":4,"scl_pin":5,"buffer_events":8192,"event_size":12,
 "ts_hz":1000000,"registers":256,"commands_max":16,"command_response_max":32,"seq_max":16,
 "register_size_max":6,
 "modes":["disabled","monitor","target","monitor+target"]}
```

### Configuration keys

| Key | Default | Meaning |
|-----|---------|---------|
| `mode` | `monitor` | operating mode |
| `address` | 0x50 | emulated 7-bit address |
| `address_enabled` (alias `enabled`) | true | respond to `address` |
| `general_call` | false | ACK address 0x00 (data `0x06` resets registers) |
| `stretch` | false | allow the emulator to hold SCL low |
| `stretch_timeout_us` | 10000 | release SCL and flag `stretch_timeout` after this |
| `autoinc` | true | register pointer advances after each register |
| `big_endian` | true | byte order of multi-byte registers |
| `default_value` | 0xFF | byte returned for unmapped registers |
| `nack_ro_write` | false | NACK data written to read-only registers |
| `nack_unmapped_write` | false | NACK data written to unmapped registers |
| `max_write_len` | 0 | NACK data bytes beyond N (0 = unlimited) |
| `busy_nack` | 0 | NACK the address the next N times |
| `ts_res` | `us` | timestamp unit: `us` (1 MHz) or `cycles` (system clock) |
| `stretch_threshold_us` | 50 | SCL low longer than this around an ACK is flagged `stretch` |
| `stuck_timeout_ms` | 100 | line low longer than this is a stuck-bus error |

`GET_CONFIG` also reports the read-only `ts_hz`. Changes are applied on core 0 between transactions.
Changing `mode` or `stretch` reconfigures the pins.

### Registers

```
SET_REGISTER reg=0x10 value=0x1234 size=2 access=ro flags=counter
{"ok":true,"cmd":"SET_REGISTER","register":{"reg":16,"access":"ro","size":2,"value":4660,"reset":4660,"flags":["counter"]}}
SET_REGISTER reg=0x20 value=1 seq=1,2,3
{"ok":true,"cmd":"SET_REGISTER","register":{"reg":32,"access":"rw","size":1,"value":1,"reset":1,"flags":[],"seq":[1,2,3],"seq_pos":0}}
```

* **Fields.** `access` is `ro`, `rw` or `wo` (default `rw`). `size` is 1–6 bytes, so values go up to 48 bits (0xFFFFFFFFFFFF). `flags` is any of
  `counter`, `clear_on_read`, `w1c` and `seq_hold`. `seq` lists up to 16 values that successive reads
  return in turn. `reset` defaults to `value` when a register is first defined.
* **Partial updates.** Calling `SET_REGISTER` on an existing register changes only the fields you give.
* **Bulk definition.** `regs` takes a list of objects with the same keys, for example
  `{"cmd":"SET_REGISTER","regs":[{"reg":0,"value":90,"access":"ro"},{"reg":1,"value":3}]}`. Keep the
  line under 4 KiB; about 32 registers fit.

### Triggers

`event` is a list from `start`, `stop`, `addr`, `data`, `nack` and `error`. The other fields
narrow the match:

* `addr`: 7-bit address.
* `rw`: `r` or `w`.
* `data` and `data_mask`: match bytes where `(byte & mask) == data`.

Setting any field enables the trigger; `enabled=false` disables it. While a trigger is enabled,
`START_CAPTURE` puts the capture in the `armed` state. The first matching event switches it to
`running` and records a `TRIGGER` event in front of the matching event.

## Events

Each event is 12 bytes, little-endian:

| Offset | Size | Field | |
|--------|------|-------|---|
| 0 | u32 | `ts_lo` | timestamp, low 32 bits |
| 4 | u16 | `ts_hi` | timestamp, high 16 bits (48-bit total, unit = 1/`ts_hz`) |
| 6 | u8 | `type` | 1 START, 2 RESTART, 3 STOP, 4 ADDR, 5 DATA, 6 ERROR, 7 OVERFLOW, 8 TRIGGER |
| 7 | u8 | `flags` | bit0 NACK, 1 READ, 2 EMU (emulator answered), 3 TARGET (addressed to the emulator), 4 GCALL, 5 STRETCH, 6 10BIT |
| 8 | u8 | `addr` | 7-bit address of the current transaction, 0xFF if none |
| 9 | u8 | `data` | ADDR: the raw address byte (addr<<1 \| R/W); DATA: the byte |
| 10 | u16 | `err` | error bits (below) |

For `OVERFLOW`, `(addr << 8) | data` is the number of events lost.

Error bits: 0x001 `bus_start_stop`, 0x002 `unexpected`, 0x004 `addr_nack`, 0x008 `data_nack`, 0x010
`buf_overflow`, 0x020 `pio_overflow`, 0x040 `pio_underflow`, 0x080 `stretch_timeout`, 0x100 `usb`,
0x200 `target_timeout`, 0x400 `scl_stuck_low`, 0x800 `sda_stuck_low`.

An error found while decoding a byte or condition is set on that event. Errors with no event of their
own (stuck bus, stretch timeout, FIFO overflow) are recorded as `ERROR` events.

### Binary frames

```
A5 5A  type  len_lo len_hi  payload[len]  checksum
```

* `type` 0x01 means the payload holds events: `len` is a multiple of 12 and at most 64 events.
* `checksum` is the XOR of all payload bytes.
* Frames are never split by a JSON line. A receiver that sees a bad checksum should drop one byte and
  search for the next `A5 5A`. JSON lines always start with `{`, so they can't be mistaken for a
  frame.

`GET_CAPTURE format=bin` sends the frames and then its JSON reply (`count`, `remaining`).
`format=json` (the default for `GET_CAPTURE`) puts the events in the reply:

```
{"ok":true,"cmd":"GET_CAPTURE","format":"json","events":[{"t":0,"type":"START"},
 {"t":3,"type":"ADDR","addr":80,"data":160,"rw":"W","ack":true},
 {"t":28,"type":"DATA","addr":80,"data":2,"rw":"W","ack":true},{"t":52,"type":"STOP","addr":80}],
 "count":4,"remaining":0}
```

### Streaming

`START_CAPTURE stream=true`, or `SET_STREAM enabled=true`, makes the device send events as soon as they
are captured. Binary frames are the default. With `format=json`, each event is sent as a line
`{"event":{...}}`. Streaming only sends while the USB TX buffer has room. When the host does not keep
up, events stay in the capture buffer, which overflows (and reports it) once full.

## Capture file format (host tool)

`i2cmon.py --bin` writes this format, and `i2cmon.py decode` reads it:

```
"I2CMCAP1"  u32 ts_hz  u32 event_count  event[event_count] (12 bytes each, as above)
```
