// Shared types for the RP2350 / RP2040 I2C monitor / target emulator.
// This header is portable (no Pico SDK dependency) so the core logic can be
// unit-tested on a host machine.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#if defined(PICO_RP2040) && PICO_RP2040
#define FW_MCU           "RP2040"
#define FW_NAME          "rp2040-i2c-monitor"
#else  // RP2350 (default target; also used for native test builds)
#define FW_MCU           "RP2350"
#define FW_NAME          "rp2350-i2c-monitor"
#endif
#define FW_VERSION       "1.0.0"
#define PROTOCOL_VERSION 1

// ---------------------------------------------------------------- modes ----
typedef enum {
    MODE_DISABLED       = 0,  // SDA/SCL released (high impedance)
    MODE_MONITOR        = 1,  // passive observation only
    MODE_TARGET         = 2,  // target emulation only
    MODE_MONITOR_TARGET = 3,  // both at the same time
} dev_mode_t;

#define MODE_HAS_MONITOR(m) (((m) & 1) != 0)
#define MODE_HAS_TARGET(m)  (((m) & 2) != 0)

// ------------------------------------------------------- capture events ----
typedef enum {
    EV_NONE     = 0,
    EV_START    = 1,
    EV_RESTART  = 2,
    EV_STOP     = 3,
    EV_ADDR     = 4,  // address byte: addr = 7-bit address, data = raw byte
    EV_DATA     = 5,  // data byte
    EV_ERROR    = 6,  // standalone error report (err holds ERR_* bits)
    EV_OVERFLOW = 7,  // capture buffer overflow: (addr << 8 | data) = events lost (saturating)
    EV_TRIGGER  = 8,  // capture trigger fired; the matching event follows
} ev_type_t;

// Event flags
#define EVF_NACK    0x01  // ACK bit was high (NACK)
#define EVF_READ    0x02  // transaction direction is READ
#define EVF_EMU     0x04  // the emulator drove SDA (ACK on address/writes, data on reads)
#define EVF_TARGET  0x08  // transaction addressed to (and accepted by) the emulator
#define EVF_GCALL   0x10  // general call (address 0, write)
#define EVF_STRETCH 0x20  // SCL was held low longer than the stretch threshold
#define EVF_10BIT   0x40  // address byte is a 10-bit addressing prefix (11110xx)

// Error bits (event err field, sticky status flags, counters)
// Emulated register values: registers are 1..REG_SIZE_MAX bytes wide.
typedef uint64_t reg_val_t;
#define REG_SIZE_MAX 6

#define ERR_BUS_START_STOP  0x0001  // START/STOP inside a byte
#define ERR_UNEXPECTED      0x0002  // unexpected transition (data outside a transaction, STOP w/o START, bytes after NACK)
#define ERR_ADDR_NACK       0x0004  // address not acknowledged
#define ERR_DATA_NACK       0x0008  // write data not acknowledged
#define ERR_BUF_OVERFLOW    0x0010  // capture buffer overflow
#define ERR_PIO_OVERFLOW    0x0020  // PIO RX FIFO overflow (monitor lost data)
#define ERR_PIO_UNDERFLOW   0x0040  // target transmit data not ready in time
#define ERR_STRETCH_TIMEOUT 0x0080  // clock stretching exceeded the timeout
#define ERR_USB             0x0100  // USB communication error
#define ERR_TARGET_TIMEOUT  0x0200  // target ACK/NACK decision not ready in time
#define ERR_SCL_STUCK_LOW   0x0400  // SCL held low longer than the stuck timeout
#define ERR_SDA_STUCK_LOW   0x0800  // SDA held low longer than the stuck timeout
#define ERR_COUNT           12

// Errors that count as "bus errors" for the error trigger (NACKs are normal protocol events).
#define ERR_MASK_BUS (0x0FFFu & ~(ERR_ADDR_NACK | ERR_DATA_NACK))

#define ADDR_NONE 0xFF

// One captured event. 12 bytes, naturally aligned, little-endian on the wire
// (the USB binary format is exactly this struct).
typedef struct {
    uint32_t ts_lo;  // timestamp ticks, bits 0..31
    uint16_t ts_hi;  // timestamp ticks, bits 32..47
    uint8_t  type;   // ev_type_t
    uint8_t  flags;  // EVF_*
    uint8_t  addr;   // 7-bit address of the current transaction, ADDR_NONE if none
    uint8_t  data;   // byte value
    uint16_t err;    // ERR_* bits
} cap_event_t;

_Static_assert(sizeof(cap_event_t) == 12, "cap_event_t must be 12 bytes");

static inline uint64_t cap_event_ts(const cap_event_t *e) {
    return ((uint64_t)e->ts_hi << 32) | e->ts_lo;
}
static inline void cap_event_set_ts(cap_event_t *e, uint64_t ts) {
    e->ts_lo = (uint32_t)ts;
    e->ts_hi = (uint16_t)(ts >> 32);
}

// --------------------------------------------------------- timestamps -----
typedef enum {
    TS_RES_US     = 0,  // 1 MHz hardware timer (1 us)
    TS_RES_CYCLES = 1,  // CPU cycle counter (1/sys_clk, 8 ns at 125 MHz)
} ts_res_t;
