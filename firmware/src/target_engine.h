// I2C target emulator engine (byte level). Runs on core 0 and drives the
// i2c_target PIO program through the HAL.
#pragma once

#include "i2cmon_types.h"
#include "regmap.h"

#define TGT_NCMDS        16
#define TGT_CMD_RESP_MAX 32
#define TGT_PREFETCH     2   // read bytes kept queued ahead in the TX FIFO

// TX FIFO words understood by i2c_target.pio
#define TGT_DEC_ACK  0x00000000u
#define TGT_DEC_NACK 0x80000000u
#define TGT_DEC_TX   0x40000000u
static inline uint32_t tgt_tx_word(uint8_t b) { return (uint32_t)(uint8_t)~b << 24; }

typedef struct {
    uint8_t  addr;                 // 7-bit target address
    bool     addr_enabled;         // respond to the address at all
    bool     general_call;         // ACK general call (address 0, write)
    bool     stretch;              // clock stretching allowed
    uint32_t stretch_timeout_us;   // max time the emulator may hold SCL
    bool     autoinc;              // register pointer auto-increment
    bool     big_endian;           // multi-byte registers: MSB first on the wire
    uint8_t  default_value;        // read value for unmapped / write-only registers
    bool     nack_ro_write;        // NACK data written to read-only registers
    bool     nack_unmapped_write;  // NACK data written to unmapped registers
    uint16_t max_write_len;        // NACK bytes after this many (incl. pointer byte), 0 = unlimited
    uint16_t busy_nack;            // NACK the next N address phases (counts down)
} tgt_cfg_t;

typedef struct {
    bool    used;
    uint8_t code;
    uint8_t len;
    uint8_t resp[TGT_CMD_RESP_MAX];
} tgt_cmd_t;

typedef enum {
    TS_IDLE = 0,  // between transactions / not addressed
    TS_ADDR,      // receiving the address byte
    TS_WRITE,     // addressed, controller writing
    TS_READ,      // addressed, controller reading
    TS_IGNORE,    // NACKed or not addressed: wait for STOP/START
} tgt_state_t;

typedef struct {
    uint8_t  reg;
    uint8_t  byte;
    uint16_t pass;
} tgt_rcur_t;

typedef struct {
    uint32_t addr_match;      // address phases ACKed
    uint32_t addr_nack;       // address phases NACKed (busy / disabled are not counted here)
    uint32_t writes;          // write transactions
    uint32_t reads;           // read transactions
    uint32_t bytes_rx;        // data bytes received
    uint32_t bytes_tx;        // data bytes confirmed transmitted
    uint32_t nack_sent;       // data bytes NACKed by the emulator
    uint32_t max_latency_us;  // worst CPU decision latency seen
} tgt_stats_t;

typedef struct tgt {
    tgt_cfg_t cfg;
    regmap_t *rm;
    tgt_cmd_t cmds[TGT_NCMDS];
    bool      active;  // emulator enabled by the operating mode

    // transaction state
    tgt_state_t st;
    bool        gcall;
    bool        acked_addr;
    uint8_t     ptr;  // register pointer (persists across transactions)

    // write
    uint16_t wr_count;  // bytes received (pointer byte included)
    uint8_t  wr_reg, wr_byte;
    reg_val_t wr_acc;
    bool     cmd_txn;
    uint8_t  wr_dec[8];  // 1 if byte n is NACKed, index n & 7
    uint16_t wr_confirmed;  // write bytes seen by the monitor

    // read
    int8_t     cmd_pending;  // command whose response the next read returns, -1 none
    bool       rd_cmd;
    uint16_t   rd_look_idx;  // command response index (lookahead)
    tgt_rcur_t rd_start, rd_look;
    uint16_t   rd_pushed, rd_confirmed;
    bool       rd_done;  // controller NACKed: no more bytes will be read
    uint8_t    rd_expect[8];

    // stretch watchdog
    bool     wait_seen;
    uint32_t wait_since_us;

    tgt_stats_t stats;
    void (*on_error)(void *ctx, uint16_t err);
    void *ctx;
} tgt_t;

void tgt_init(tgt_t *t, regmap_t *rm);
void tgt_default_cfg(tgt_cfg_t *cfg);
void tgt_set_active(tgt_t *t, bool active);

// Bus events (from the monitor state machine; latency critical).
// `repeated`: START inside a transaction (Sr) rather than after a STOP.
void tgt_on_start(tgt_t *t, bool repeated);
void tgt_on_stop(tgt_t *t);
// Byte from the target state machine RX FIFO.
void tgt_on_rx(tgt_t *t, uint8_t byte);
// Keep the transmit queue filled, run the stretch watchdog.
void tgt_poll(tgt_t *t);
// Decoded bus event (monitor), used to confirm what was really transferred.
void tgt_on_bus_event(tgt_t *t, const cap_event_t *ev);

// True while a transaction addressed to the emulator is in progress (ACKed).
bool tgt_owns_transaction(const tgt_t *t);

// Command table
bool tgt_set_cmd(tgt_t *t, const tgt_cmd_t *cmd);
bool tgt_del_cmd(tgt_t *t, uint8_t code);
void tgt_clear_cmds(tgt_t *t);
const tgt_cmd_t *tgt_find_cmd(const tgt_t *t, uint8_t code);
