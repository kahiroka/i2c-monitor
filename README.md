# RP2350 / RP2040 I²C Monitor and Target Emulator

Firmware for a Raspberry Pi Pico 2 (RP2350, the default) or the original Pico (RP2040), plus a host tool. It
does two things:

* **Passive I²C monitor.** It decodes START, repeated START, STOP, address, data and ACK/NACK at up to 1 MHz
  (Fast-mode Plus). Every event gets a timestamp, the events are stored in a circular buffer, and the
  firmware detects bus errors. It never drives the bus.
* **I²C target emulator.** It answers at a runtime-configurable 7-bit address. It has a 256-entry register
  map, command responses, read sequences, NACK behaviour, optional clock stretching and firmware
  callbacks.

Both can run at the same time (`monitor+target`). Captured traffic is then tagged with what the emulator
did.

```
host/        i2cmon.py: CLI (live view, filters, CSV/JSON/binary export, config)
firmware/    pio/ (PIO programs), src/ (C sources)
tests/       native unit tests, cycle-level PIO co-simulation, host-tool tests
docs/        PROTOCOL.md: USB command protocol reference
```

## Hardware

| Signal | Pico pin | Notes |
|--------|----------|-------|
| SDA    | GP4      | connect directly to the bus SDA |
| SCL    | GP5      | must be SDA + 1 (PIO pin mapping) |
| GND    | any GND  | **common ground with the bus is required** |

* Use a **3.3 V** bus. RP2040 GPIOs are not 5 V tolerant. RP2350 digital GPIOs are rated 5 V tolerant
  only while the chip is powered (check the RP2350 datasheet for the conditions). For 5 V buses on
  either chip, use a bidirectional level shifter (for example PCA9306) or an I²C buffer.
* RP2350 erratum E9 (inputs can latch at about 2 V when driven only weakly) does not affect a normal
  bus: its pull-up resistors, and devices pulling low, are much stronger than the leakage. A
  floating, unconnected bus reads undefined levels on either chip.
* The Pico adds no pull-ups. The bus must have its own. Internal pulls are disabled so the bus is not
  loaded.
* The pins are open-drain only. The output latch is forced low and only the output enable is toggled,
  so the firmware can never drive SDA or SCL high. In `monitor` and `disabled` modes the output enables
  are forced off in the pad override, whatever the PIO does. SCL is only ever driven when clock
  stretching is enabled.
* You can change the pins in `firmware/src/board_config.h` (`I2C_SDA_PIN`). An optional `BUS_EN_PIN` can
  drive an external isolation switch.

LED: on solid while capturing, slow blink otherwise.

## Building the firmware

You need the Pico SDK 2.x. The project is set up for the VS Code Pico extension layout (`~/.pico-sdk`),
and works with any SDK when `PICO_SDK_PATH` is set.

```sh
export PATH=$HOME/.pico-sdk/toolchain/15_2_Rel1/bin:$HOME/.pico-sdk/ninja/v1.13.2:$PATH
cmake -S . -B build -G Ninja                         # Pico 2 / RP2350 (default)
cmake -S . -B build-rp2040 -G Ninja -DPICO_BOARD=pico   # original Pico / RP2040
ninja -C build
# flash: hold BOOTSEL, plug in, copy build/i2c_monitor.uf2 to the RP2350 (or RPI-RP2) drive
# or:    picotool load -x build/i2c_monitor.uf2 -f
```

The board is stored in the CMake cache. To switch an existing build directory to another chip, delete
it first (or pass `-DPICO_BOARD=...` again). On RP2350 the firmware runs on the Arm cores
(`rp2350-arm-s`). Both chips run the system clock at 125 MHz (see `SYS_CLOCK_KHZ` in `board_config.h`),
so the PIO timing is the same on both.

The time-critical code runs from RAM (`copy_to_ram`), so flash access never adds latency.

## Host tool

The host tool needs Python ≥ 3.8 and `pyserial` (`pip install pyserial`). It runs on Linux, macOS and
Windows, and finds the device automatically by its USB product string. Use `-p PORT` to pick a port.

```sh
python3 host/i2cmon.py info
python3 host/i2cmon.py capture                         # live view, Ctrl-C to stop
python3 host/i2cmon.py capture --addr 0x50,0x51 --csv bus.csv --bin bus.bin
python3 host/i2cmon.py capture --errors-only --duration 60
python3 host/i2cmon.py decode bus.bin --json bus.json  # offline decode/convert
```

Live output is one line per transaction:

```
    1.204311  S 0x50 W [02 de ad] P
    1.204522  S 0x50 W [02] Sr 0x50 R [de ad-] P  <emu>
    1.209002  S 0x48 W NACK P
```

`-` after a byte means NACK. `<emu>` marks transactions answered by the emulator. `<stretch>` means
clock stretching was seen. Errors appear as `<ERR:...>`.

### Target emulation

```sh
python3 host/i2cmon.py mode monitor+target
python3 host/i2cmon.py address 0x50                    # --gc enables general call, --disable stops answering
python3 host/i2cmon.py reg set 0x00 0x5A --access ro   # WHO_AM_I
python3 host/i2cmon.py reg set 0x10 0x1234 --size 2    # 16-bit register, big-endian by default
python3 host/i2cmon.py reg set 0x20 0 --seq 1,2,3,4    # successive reads return 1,2,3,4,1,...
python3 host/i2cmon.py reg set 0x30 0 --flags counter  # increments on every read
python3 host/i2cmon.py cmd set 0xA5 0x01 0x02          # writing 0xA5 makes the next read return 01 02
python3 host/i2cmon.py config stretch=true autoinc=false nack_ro_write=true
python3 host/i2cmon.py reg load host/profiles/example_sensor.json
python3 host/i2cmon.py reg dump my_device.json         # save the current setup as a profile
```

Each register has these properties:

* **access**: `ro`, `rw` or `wo`.
* **size**: 1–6 bytes. Endianness comes from `big_endian`.
* **reset value**: restored by `RESET_REGISTERS` or a general-call reset (`0x00 0x06`).
* **flags**: `counter` (value increments after each read), `clear_on_read`, `w1c` (writing 1 clears a
  bit) and `seq_hold` (a read sequence stops at its last value instead of wrapping).

Reading an unmapped register returns `default_value`. Writes to unmapped or read-only registers are
accepted and ignored, unless `nack_unmapped_write` or `nack_ro_write` is set. `max_write_len` NACKs any
data beyond N bytes. `busy_nack=N` NACKs the address N times, then ACKs, to emulate a device that is
busy.

The protocol is register-pointer style: the first byte written sets the register pointer, later bytes
are written to registers, and reads start at the pointer. Multi-byte registers are transferred whole,
and the pointer auto-increments per register unless `autoinc=false`. If the first written byte matches
a configured command code, the next read returns that command's response bytes. The response is
consumed once it has been read.

**Dynamic callbacks.** For behaviour that cannot be configured, override the weak hooks in
`firmware/src/tgt_hooks.h` (`tgt_hook_read`, `tgt_hook_write`, `tgt_hook_command`,
`tgt_hook_nack_write`, …) in your own source file. They run on core 0 in the I²C path, so keep them
short, or enable clock stretching.

### Triggers

```sh
python3 host/i2cmon.py trigger --event addr --addr 0x50 --rw w
python3 host/i2cmon.py capture --no-clear
```

When a trigger is set, `START_CAPTURE` arms capture instead of starting it. Recording starts at the
first event that matches, and a `TRIGGER` marker is placed in the stream. The trigger can match on
event kind (start, stop, addr, data, nack, error), address, R/W, and data with a mask.

## Architecture

```
            core 0 (RAM, polling loop)                       core 1
 PIO0 SM0 ─ monitor program ──► mon decoder ──► capture ring ──► USB CDC (TinyUSB)
 PIO1 SM0 ─ target  program ◄─► target engine ◄─ ctl queue ◄──── command parser (JSON lines)
                 ▲                   │                      ──► binary event frames
                 └── regmap / hooks ─┘
```

* **Monitor PIO** (`firmware/pio/i2c_monitor.pio`, 62.5 MHz). Samples SDA on SCL rising edges, detects
  START/STOP as SDA edges while SCL is high, and has a short glitch filter. It pushes one word per byte
  (data + ACK bit) or per condition. A START or STOP inside a byte is reported with its bit position,
  which becomes a `bus_start_stop` error.
* **Target PIO** (`firmware/pio/i2c_target.pio`, 31.25 MHz). Receives bytes and drives ACK/NACK and
  read data through the pin directions only. After a STOP, or a read that ended with NACK, it detects
  the next START by itself, so a busy CPU cannot miss an address. The CPU queues ACK/NACK decisions
  and prefetches read bytes ahead of time.
  * **Clock stretching off:** decisions must arrive within one bit time. If they are late, the target
    NACKs and reports `target_timeout` / `pio_underflow` instead of corrupting the bus.
  * **Clock stretching on:** the PIO holds SCL low wherever it waits for the CPU. A watchdog releases
    the bus and reports `stretch_timeout` after `stretch_timeout_us`.
* **Monitor as ground truth.** Read bytes, register pointers and side effects (counters,
  clear-on-read, sequences) are committed only for bytes that the monitor saw clocked out. Prefetched
  but unread bytes have no effect. In `target`-only mode the monitor still runs internally but nothing
  is recorded.
* **Capture.** A lock-free single-producer/single-consumer ring of 8192 events of 12 bytes each.
  * Timestamps are 48-bit: 1 µs ticks from the hardware timer (`ts_res=us`), or 8 ns CPU cycles from an
    extended SysTick (`ts_res=cycles`).
  * When the ring is full, new events are dropped and counted. An `OVERFLOW` event with the number lost
    is inserted when space frees up.
* **Cores.** Core 0 does only bus work. Configuration changes go through a queue and are applied
  between transactions. Core 1 runs USB and the protocol.

## Error detection

| Error | Meaning |
|-------|---------|
| `bus_start_stop` | START/STOP condition inside a byte (glitch, collision, or a controller reset) |
| `unexpected` | data outside a transaction, STOP without START, traffic after a NACK |
| `addr_nack` / `data_nack` | not errors as such: counted and flagged on the event |
| `buf_overflow` | capture ring full, events dropped |
| `pio_overflow` | a PIO RX FIFO overflowed (the CPU fell behind the bus) |
| `pio_underflow` | the target had no read byte ready in time |
| `target_timeout` | the target's ACK decision was late (no stretching) |
| `stretch_timeout` | the target held SCL longer than `stretch_timeout_us` |
| `scl_stuck_low` / `sda_stuck_low` | a line held low longer than `stuck_timeout_ms` |
| `usb` | host not reading or a transmit failure |

Each error is counted in `GET_STATUS`, latched in `error_flags` until `CLEAR_ERRORS`, and recorded in
the capture stream.

## Tests

```sh
cmake -S tests -B build-tests -G Ninja && ninja -C build-tests
ctest --test-dir build-tests --output-on-failure
```

* **unit_tests** cover the C core: JSON parser, ring buffer, register map, monitor decoder, target
  engine, device and command layers, against a mock HAL. They build with ASan/UBSan.
* **pio_cosim** runs both assembled PIO programs in a cycle-level PIO model. It uses an open-drain bus
  model with rise times, a bit-banged controller and a CPU latency model, with the real C core
  (`libi2ccore`) acting as the CPU. Scenarios:
  * register write and read at 100 kHz, 400 kHz and 1 MHz;
  * clock stretching with a 20 µs CPU;
  * late-CPU detection without stretching;
  * zero hold time, glitch filtering, STOP inside a byte, back-to-back long reads and busy-NACK.
* **host_tool** drives `host/i2cmon.py` end to end against the real command layer through a fake
  serial port.

## Limitations

* **7-bit addressing only.** Ten-bit addresses are captured as their two bytes (flagged `10bit`) but
  cannot be emulated.
* **1 MHz without stretching is tight.** The CPU has about one bit time (~1 µs at 1 MHz) to decide
  each write ACK. Bytes for reads are prefetched, so reads are not affected. Slow hooks need stretching
  enabled.
* **External stretching is detected heuristically.** The monitor flags stretching by another device
  (`stretch` flag) when SCL stays low longer than `stretch_threshold_us` around an ACK. Without a time
  base for the controller's nominal clock, short stretches can't be told apart from a slow controller.
* **Glitch filter.** It rejects pulses shorter than about 50 ns. Narrower controller timing than the
  I²C specification may be misread.
* **USB bandwidth.** Full-speed CDC (about 1 MB/s in practice) carries about 80 k events/s
  continuously. A saturated 1 MHz bus produces more than that. The 8192-event buffer absorbs bursts,
  and longer saturation is reported as overflow.
* **USB IDs.** The device uses the Raspberry Pi VID and the Pico SDK's CDC PID (`2E8A:000A`). Change
  them in `board_config.h` before distributing devices.

See [docs/PROTOCOL.md](docs/PROTOCOL.md) for the complete command reference.
