// Hardware abstraction used by the portable core (monitor/target engines and
// device logic). Implemented by hal_pico.c on the RP2350 / RP2040 and by mocks /
// simulators in the host tests.
#pragma once

#include "i2cmon_types.h"

// ---- target state machine (PIO1) ----
void     hal_tgt_push(uint32_t word);  // write to TX FIFO (never blocks in practice: depth 4, CPU keeps <= 3)
uint32_t hal_tgt_tx_level(void);       // words in TX FIFO
bool     hal_tgt_pop(uint32_t *word);  // read RX FIFO, false if empty
void     hal_tgt_restart(void);        // release lines, clear FIFOs, jump to `start` (receive address now)
void     hal_tgt_idle(void);           // release lines, clear FIFOs, jump to `idle` (wait for next START)
void     hal_tgt_park(void);           // release lines, clear FIFOs, jump to `dead` (do nothing)
void     hal_tgt_drain_tx(void);       // discard queued TX words without moving the SM

typedef enum { TGT_SM_DEAD = 0, TGT_SM_IDLE, TGT_SM_RX, TGT_SM_TX } tgt_sm_where_t;
tgt_sm_where_t hal_tgt_where(void);    // which part of the program the SM is in
bool     hal_tgt_waiting_cpu(void);    // SM is stalled at a stretch point waiting for the CPU
bool     hal_tgt_decision_late(void);  // SM waits for an ACK decision but SCL is already high

// ---- pins / modes ----
void hal_set_mode(dev_mode_t mode, bool stretch);

// ---- time ----
uint64_t hal_ts_now(void);       // capture timestamp ticks
uint32_t hal_ts_hz(void);        // ticks per second
void     hal_ts_set_res(ts_res_t res);
uint32_t hal_time_us32(void);    // free-running microseconds (wraps)
